#include <WorldManager/include/coreOnly/tye/world/AccessRegistry.hpp>
#include "../fixtures/TestHostInterfaceSupport.hpp"
#include <WorldManager/include/coreOnly/tye/world/AccessCAbiBridge.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceLoadScope.hpp>
#include "WorldManager/control/WorldObjectHostPrivate.hpp"
#include <WorldManager/include/coreOnly/tye/world/WorldManager.hpp>
#include <common/include/coreOnly/tye/common/EventLog.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldManagerTestHooks.hpp>
#include <Executor/include/coreOnly/tye/executor/Executor.hpp>
#include <Executor/include/coreOnly/tye/executor/AsyncCommandContext.hpp>
#include <Executor/include/coreOnly/tye/executor/AsyncTaskGroupRuntimeTestHooks.hpp>
#include <Executor/include/coreOnly/tye/execution/CommandRunContextHostAccess.hpp>
#include <Executor/include/coreOnly/tye/execution/AsyncCAbiHostBridge.hpp>
#include <Scheduler/include/coreOnly/tye/scheduler/Scheduler.hpp>
#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeChangeCoordinator.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManager.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModulePlanBudget.hpp>
#include <WorldManager/include/Support/tye/world/WorldSystemHost.hpp>
#include <chrono>
#include <thread>
#include <iostream>
#include <stdexcept>
#include <functional>
#include <cstring>
#include <ModuleManager/service/SharedLibrary.hpp>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <new>
#if defined(_MSC_VER)
#include <malloc.h>
#endif

struct AccessAllocation { void* Address = nullptr; std::size_t Size = 0; };
static thread_local std::array<AccessAllocation, 256> AccessAllocations{};
static thread_local bool TraceAccessStorage = false, AccessTraceOverflow = false;
static thread_local std::ptrdiff_t AccessRejectAfter = -1;
static const void* WatchedAccessStorage = nullptr;
static const tye::BudgetLedger* AccessStorageLedger = nullptr;
static std::uint64_t AccessStorageBudgetId = 0;
static bool AccessStorageFreed = false, AccessRefundAfterFree = false, AccessCodeLiveAtFree = false;
static std::weak_ptr<const void> AccessCodeAtFree;
static unsigned AccessStorageRefunds = 0;
void FreeAccessStorage(void* pointer, bool aligned = false) noexcept {
    if (TraceAccessStorage) for (auto& allocation : AccessAllocations)
        if (allocation.Address == pointer) allocation = {};
    const bool watched = pointer && pointer == WatchedAccessStorage;
    if (watched) AccessCodeLiveAtFree = !AccessCodeAtFree.expired();
#if defined(_MSC_VER)
    if (aligned) _aligned_free(pointer); else std::free(pointer);
#else
    static_cast<void>(aligned); std::free(pointer);
#endif
    if (watched) { AccessStorageFreed = true; WatchedAccessStorage = nullptr; }
}
void* operator new(std::size_t bytes) {
    if (AccessRejectAfter == 0) { AccessRejectAfter = -1; throw std::bad_alloc{}; }
    if (AccessRejectAfter > 0) --AccessRejectAfter;
    if (auto* pointer = std::malloc(bytes ? bytes : 1)) {
        if (TraceAccessStorage) {
            bool found = false;
            for (auto& allocation : AccessAllocations) if (!allocation.Address) {
                allocation = {pointer, bytes}; found = true; break;
            }
            if (!found) AccessTraceOverflow = true;
        }
        return pointer;
    }
    throw std::bad_alloc{};
}
void* operator new[](std::size_t bytes) { return ::operator new(bytes); }
void operator delete(void* pointer) noexcept { FreeAccessStorage(pointer); }
void operator delete[](void* pointer) noexcept { FreeAccessStorage(pointer); }
void operator delete(void* pointer, std::size_t) noexcept { FreeAccessStorage(pointer); }
void operator delete[](void* pointer, std::size_t) noexcept { FreeAccessStorage(pointer); }
void* operator new(std::size_t bytes, std::align_val_t alignment) {
    void* pointer = nullptr;
#if defined(_MSC_VER)
    pointer = _aligned_malloc(bytes ? bytes : 1, static_cast<std::size_t>(alignment));
#else
    if (posix_memalign(&pointer, static_cast<std::size_t>(alignment), bytes ? bytes : 1) != 0) pointer = nullptr;
#endif
    if (pointer) return pointer;
    throw std::bad_alloc{};
}
void* operator new[](std::size_t bytes, std::align_val_t alignment) { return ::operator new(bytes, alignment); }
void operator delete(void* pointer, std::align_val_t) noexcept { FreeAccessStorage(pointer, true); }
void operator delete[](void* pointer, std::align_val_t) noexcept { FreeAccessStorage(pointer, true); }
void operator delete(void* pointer, std::size_t, std::align_val_t) noexcept { FreeAccessStorage(pointer, true); }
void operator delete[](void* pointer, std::size_t, std::align_val_t) noexcept { FreeAccessStorage(pointer, true); }

using namespace tye;
namespace {
struct ProviderStaticExitObserver final {
    bool Armed = false;
    void* Context = nullptr;
    std::weak_ptr<const void> Storage, Code, Ledger, Session;
    ~ProviderStaticExitObserver() {
        if (!Armed) return;
        bool valid = false;
        try {
            valid = !AccessRegistry::ResolveProvider(Context) && Storage.expired() && Code.expired() &&
                Ledger.expired() && Session.expired();
        } catch (...) {}
        if (!valid) {
            std::fputs("provider static route cleanup failed\n", stderr);
            std::_Exit(EXIT_FAILURE);
        }
        std::fputs("provider static route retired\n", stdout);
    }
} ProviderExitObserver;
// These owners are initialized before main; the route is first used in main.
// Destruction must not depend on a later function-static mutex surviving them.
std::unique_ptr<AccessRegistry> StaticProviderDirectory;
std::shared_ptr<AccessProviderSession> StaticProviderSession;

void Require(bool value, const char* message) { if (!value) throw std::runtime_error(std::string(message)); }
template<class T> void ErrorIs(const Result<T>& result, const char* code) {
    Require(!result && result.GetError().Code() == code, code);
}
bool Conflicts(const AccessRegistry::Grant& a, const AccessRegistry::Grant& b) {
    for (const auto& left : a.Footprint()) for (const auto& right : b.Footprint())
        if (left.Key == right.Key && (left.Mode == CommandAccessMode::Write || right.Mode == CommandAccessMode::Write)) return true;
    return false;
}
void ObserveAccessRefund(const BudgetLedger* ledger, std::uint64_t id, BudgetReservationState) noexcept {
    if (ledger == AccessStorageLedger && id == AccessStorageBudgetId) {
        ++AccessStorageRefunds; AccessRefundAfterFree = AccessStorageFreed;
    }
}
void TestAccessDirectoryStorageBudget() {
    unsigned observations = 0, early = 0, weakDelays = 0, codeAtFree = 0;
    const ModuleGenerationOwner owner{{84, 1}, 1};
    for (unsigned kind = 0; kind != 3; ++kind) for (bool weak : {false, true}) {
        auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults()); Require(bool(made), "Access storage ledger");
        std::shared_ptr<BudgetLedger> ledger = std::move(made).Value();
        AccessAllocations.fill({}); AccessTraceOverflow = false; TraceAccessStorage = true;
        auto registry = AccessRegistry::Create(9911, ledger, 4); Require(bool(registry), "Original directory allocation");
        std::shared_ptr<AccessProviderSession> session;
        std::shared_ptr<const void> code = kind == 2 ? std::make_shared<int>(7) : nullptr;
        if (kind) {
            auto madeSession = registry.Value()->CreateProviderSession(owner, MakeStaticAsyncScopeIdentity(owner), nullptr, code);
            Require(bool(madeSession), "Original session allocation"); session = std::move(madeSession).Value();
        }
        TraceAccessStorage = false; Require(!AccessTraceOverflow, "Access allocation trace capacity");
        auto storage = kind == 2 ? world_test::AccessStorageAccess::CaptureSession(session) :
            world_test::AccessStorageAccess::Capture(*registry.Value(), kind == 1);
        Require(storage.Storage && storage.Reservation && !storage.Owner.expired(), "Original Access storage identity");
        const auto address = reinterpret_cast<std::uintptr_t>(storage.Storage);
        const void* allocation = nullptr;
        for (const auto& entry : AccessAllocations) {
            const auto start = reinterpret_cast<std::uintptr_t>(entry.Address);
            if (entry.Address && address >= start && address - start < entry.Size) {
                Require(!allocation, "Overlapping Access allocation trace"); allocation = entry.Address;
            }
        }
        Require(allocation, "Original Access allocation address");
        AccessCodeAtFree = code; code.reset();
        if (!weak) storage.Owner.reset();
        WatchedAccessStorage = allocation; AccessStorageLedger = ledger.get(); AccessStorageBudgetId = storage.Reservation;
        AccessStorageFreed = false; AccessRefundAfterFree = false; AccessCodeLiveAtFree = false; AccessStorageRefunds = 0;
        budget_ledger_test::SetRetirementHook(&ObserveAccessRefund);
        if (kind == 1) {
            registry.Value().reset();
            Require(!AccessStorageRefunds && !AccessStorageFreed, "Session must retain the original publication owner");
        }
        if (kind) session.reset(); else registry.Value().reset();
        budget_ledger_test::SetRetirementHook(nullptr);
        Require(AccessStorageRefunds == 1 && storage.Owner.expired(), "Exact Access reservation retirement");
        ++observations; early += !AccessRefundAfterFree; weakDelays += !AccessStorageFreed;
        storage.Owner.reset();
        Require(AccessStorageFreed && !WatchedAccessStorage, "Access physical allocation release");
        if (kind == 2) { codeAtFree += AccessCodeLiveAtFree; Require(AccessCodeAtFree.expired(), "Session code owner final release"); }
        AccessCodeAtFree.reset(); AccessStorageBudgetId = 0; AccessStorageLedger = nullptr;
        registry.Value().reset();
        Require(!ledger->Snapshot().Global.ChargedBytes && !ledger->Snapshot().Global.ReservedBytes, "Access final exact refund");
    }
    unsigned directoryFailures = 0, sessionFailures = 0;
    {
        auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults()); Require(bool(made), "Access failure ledger");
        std::shared_ptr<BudgetLedger> ledger = std::move(made).Value();
        bool created = false;
        for (std::ptrdiff_t index = 0; index != 16 && !created; ++index) {
            AccessRejectAfter = index;
            auto result = AccessRegistry::Create(9912, ledger, 4);
            AccessRejectAfter = -1;
            if (!result) { ++directoryFailures; ErrorIs(result, "access.allocation_failed"); }
            else { created = true; result.Value().reset(); }
            Require(!ledger->Snapshot().Global.ChargedBytes && !ledger->Snapshot().Global.ReservedBytes,
                "Partial directory owner preparation must unwind its original budget");
        }
        Require(created && directoryFailures, "Actual directory allocation failures and retry");
        auto registry = AccessRegistry::Create(9913, ledger, 4); Require(bool(registry), "Session failure directory");
        const auto before = ledger->Snapshot().Global;
        created = false;
        for (std::ptrdiff_t index = 0; index != 8 && !created; ++index) {
            AccessRejectAfter = index;
            auto result = registry.Value()->CreateProviderSession(owner, MakeStaticAsyncScopeIdentity(owner));
            AccessRejectAfter = -1;
            if (!result) { ++sessionFailures; ErrorIs(result, "access.allocation_failed"); }
            else { created = true; result.Value().reset(); }
            const auto after = ledger->Snapshot().Global;
            Require(after.ChargedBytes == before.ChargedBytes && after.ReservedBytes == before.ReservedBytes,
                "Partial session owner preparation must preserve the original directory");
        }
        Require(created && sessionFailures, "Actual session allocation failure and retry");
        registry.Value().reset();
        Require(!ledger->Snapshot().Global.ChargedBytes && !ledger->Snapshot().Global.ReservedBytes, "Access failure final refund");
    }
    std::cout << "access_directory_storage observations=" << observations << " early_refunds=" << early
        << " weak_delays=" << weakDelays << " code_at_free=" << codeAtFree << "/2"
        << " directory_failures=" << directoryFailures << " session_failures=" << sessionFailures << '\n';
    Require(observations == 6 && !early && !weakDelays && codeAtFree == 2,
        "Access directory/publication/session storage refunded or lost code before actual free");
}
world_test::AccessStorageAccess::Observation PreparedNativeStorage{};
void ObserveNativeStorage(const void* address, std::uint64_t id, std::weak_ptr<const void> owner) noexcept {
    PreparedNativeStorage = {address, id, std::move(owner)};
}
struct BackingStorageProbe {
    std::array<std::uint64_t, 4> Data{};
    std::weak_ptr<const void> Code;
    unsigned Drops = 0;
    bool CodeAtDrop = false;
};
AsyncRuntimeGrant BackingProviderGrant(ModuleGenerationOwner owner) {
    AsyncRuntimeGrant grant;
    grant.Scope = MakeStaticAsyncScopeIdentity(owner);
    grant.GrantedFeatures = AsyncHostFeatureBit(AsyncHostFeature::AccessGrant);
    grant.QueueDepth = grant.MaxAdmittedTasks = grant.MaxExecutingTasks = grant.MaxNestedDepth = 1;
    grant.WorkBudgetBytes = grant.ResultBudgetBytes = 4096;
    grant.PackageRevision = grant.DeclarationHash = grant.ManifestFingerprint = grant.PlanInputFingerprint = 1;
    grant.PolicyRevision = AsyncHostPolicyRevision;
    TestAttachHostSelection(grant); grant.PlanFingerprint = ComputeAsyncRuntimePlanFingerprint(owner, grant);
    return grant;
}
TyeNativeBackingV1 CBackingDescriptor(BackingStorageProbe& probe, const TyeAccessRangeV1& range) {
    TyeNativeBackingV1 descriptor{};
    descriptor.StructSize = sizeof(descriptor); descriptor.PartitionCount = 1;
    descriptor.IndependencePolicy = TYE_ACCESS_INDEPENDENT_ROOT;
    descriptor.LayoutRevision = 1; descriptor.ByteExtent = sizeof(probe.Data);
    descriptor.Alignment = alignof(std::uint64_t); descriptor.Base = probe.Data.data();
    descriptor.Partitions = &range; descriptor.StorageOwner = &probe;
    descriptor.DropStorageOwner = [](void* p) {
        auto& value = *static_cast<BackingStorageProbe*>(p); ++value.Drops; value.CodeAtDrop = !value.Code.expired();
    };
    descriptor.Authorize = [](const void*, const TyeAccessConsumerV1*, std::uint32_t) -> std::uint32_t { return 1; };
    return descriptor;
}
void TestAccessBackingStorageBudget() {
    unsigned observations = 0, early = 0, weakDelays = 0, codeAtFree = 0;
    const ModuleGenerationOwner owner{{85, 1}, 1};
    for (unsigned kind = 0; kind != 3; ++kind) for (bool weak : {false, true}) {
        auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults()); Require(bool(made), "Backing storage ledger");
        std::shared_ptr<BudgetLedger> ledger = std::move(made).Value();
        auto registry = AccessRegistry::Create(9921, ledger, 4); Require(bool(registry), "Backing original directory");
        auto probe = std::make_shared<BackingStorageProbe>();
        auto code = std::make_shared<int>(11); probe->Code = code;
        AccessAllocations.fill({}); AccessTraceOverflow = false; TraceAccessStorage = true;
        AccessBackingHandle handle;
        PreparedNativeStorage = {};
        if (!kind) {
            const std::array<AccessRange, 1> ranges{{{0, sizeof(probe->Data)}}};
            NativeAccessBacking descriptor{owner, MakeStaticAsyncScopeIdentity(owner), probe->Data.data(),
                sizeof(probe->Data), 8, 1, ranges, code, probe,
                [](const void*, const AccessConsumer&, std::uint32_t) -> std::uint32_t { return 1; }};
            auto registered = registry.Value()->RegisterNative(descriptor); Require(bool(registered), "Backing original C++ native root");
            handle = registered.Value();
        } else {
            auto grant = BackingProviderGrant(owner);
            auto session = registry.Value()->CreateProviderSession(owner, grant.Scope, &grant, code);
            Require(bool(session), "Backing original provider session");
            {
                auto provider = AccessRegistry::ResolveProvider(session.Value()->Context()); Require(bool(provider), "Backing original provider view");
                const TyeAccessRangeV1 range{0, sizeof(probe->Data)};
                const auto descriptor = CBackingDescriptor(*probe, range);
                if (kind == 2) world_test::AccessStorageAccess::SetNativeStoragePreparedHook(&ObserveNativeStorage);
                auto registered = provider.Value().RegisterProviderNative(descriptor);
                world_test::AccessStorageAccess::SetNativeStoragePreparedHook(nullptr);
                Require(bool(registered), "Backing original C wrapper/root"); handle = registered.Value();
            }
            session.Value().reset(); // Only the original Root retains session/code.
        }
        TraceAccessStorage = false; Require(!AccessTraceOverflow, "Backing trace bounded capacity");
        auto storage = kind == 2 ? std::move(PreparedNativeStorage) :
            world_test::AccessStorageAccess::CaptureRoot(*registry.Value(), handle);
        Require(storage.Storage && storage.Reservation && !storage.Owner.expired(), "Backing original storage identity");
        const auto address = reinterpret_cast<std::uintptr_t>(storage.Storage);
        const void* allocation = nullptr;
        for (const auto& entry : AccessAllocations) {
            const auto start = reinterpret_cast<std::uintptr_t>(entry.Address);
            if (entry.Address && address >= start && address - start < entry.Size) {
                Require(!allocation, "Overlapping backing trace"); allocation = entry.Address;
            }
        }
        Require(allocation, "Backing actual allocation");
        AccessCodeAtFree = code; code.reset();
        if (!weak) storage.Owner.reset();
        WatchedAccessStorage = allocation; AccessStorageLedger = ledger.get(); AccessStorageBudgetId = storage.Reservation;
        AccessStorageFreed = false; AccessRefundAfterFree = false; AccessCodeLiveAtFree = false; AccessStorageRefunds = 0;
        budget_ledger_test::SetRetirementHook(&ObserveAccessRefund);
        Require(bool(registry.Value()->Release(owner, handle)), "Backing original view release");
        budget_ledger_test::SetRetirementHook(nullptr);
        Require(AccessStorageRefunds == 1 && storage.Owner.expired(), "Backing exact original reservation retirement");
        ++observations; early += !AccessRefundAfterFree; weakDelays += !AccessStorageFreed;
        storage.Owner.reset();
        // The original weak Root index may retain an already-dead combined
        // block on the old producer; finish real directory cleanup before fail.
        registry.Value().reset();
        Require(AccessStorageFreed && !WatchedAccessStorage, "Backing actual final free");
        codeAtFree += AccessCodeLiveAtFree;
        Require(AccessCodeAtFree.expired() && (!kind || (probe->Drops == 1 && probe->CodeAtDrop)),
            "Native storage Drop/code ownership must finish exactly once");
        AccessCodeAtFree.reset(); AccessStorageBudgetId = 0; AccessStorageLedger = nullptr;
        Require(!ledger->Snapshot().Global.ChargedBytes && !ledger->Snapshot().Global.ReservedBytes, "Backing exact final refund");
    }
    unsigned failures = 0;
    {
        auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults()); Require(bool(made), "Backing failure ledger");
        std::shared_ptr<BudgetLedger> ledger = std::move(made).Value();
        auto registry = AccessRegistry::Create(9922, ledger, 4); Require(bool(registry), "Backing failure directory");
        auto code = std::make_shared<int>(12); const auto grant = BackingProviderGrant(owner);
        auto session = registry.Value()->CreateProviderSession(owner, grant.Scope, &grant, code); Require(bool(session), "Backing failure session");
        auto probe = std::make_shared<BackingStorageProbe>(); probe->Code = code;
        const TyeAccessRangeV1 range{0, sizeof(probe->Data)};
        auto descriptor = CBackingDescriptor(*probe, range);
        {
            TyeAbiHostExtensionRequest query{};
            query.StructSize = sizeof(query); query.MinimumVersion = 1; query.MinimumStructSize = sizeof(TyeAccessProviderV1);
            query.Scope = TYE_ABI_HOST_SCOPE_OBJECT; query.InterfaceId = TYE_ACCESS_PROVIDER_INTERFACE_ID;
            query.ContractHash = TYE_ACCESS_PROVIDER_CONTRACT_HASH;
            TyeAccessProviderV1 table{}; TyeAbiModuleError error{};
            Require(QueryAccessProviderExtension(session.Value()->Context(), &query, &table, sizeof(table), &error), "Backing original C provider");
            const auto before = ledger->Snapshot().Global;
            bool registered = false;
            for (std::ptrdiff_t index = 0; index != 16 && !registered; ++index) {
                TyeBacking token{};
                AccessRejectAfter = index;
                const bool accepted = table.RegisterNative(table.Header.Context, &descriptor, &token, &error) != 0;
                AccessRejectAfter = -1;
                if (!accepted) { ++failures; Require(!probe->Drops, "Failed registration must not adopt caller storage"); }
                else {
                    registered = true;
                    Require(table.Release(table.Header.Context, token, &error), "Backing successful retry release");
                }
                const auto after = ledger->Snapshot().Global;
                Require(after.ChargedBytes == before.ChargedBytes && after.ReservedBytes == before.ReservedBytes,
                    "Backing failure/rollback must preserve original directory fees");
            }
            Require(registered && failures && probe->Drops == 1 && probe->CodeAtDrop, "Backing actual allocation failures/retry/adoption");
        }
        session.Value().reset(); registry.Value().reset();
        Require(!ledger->Snapshot().Global.ChargedBytes && !ledger->Snapshot().Global.ReservedBytes, "Backing failure final refund");
    }
    std::cout << "access_backing_storage observations=" << observations << " early_refunds=" << early
        << " weak_delays=" << weakDelays << " code_at_free=" << codeAtFree << "/6 failures=" << failures << '\n';
    Require(observations == 6 && !early && !weakDelays && codeAtFree == 6,
        "Access backing storage refunded/delayed or lost original code before actual free");
}
void TestNoSessionHostClosure() {
    auto budget = BudgetLedger::Create(BudgetLedgerConfig::Defaults()); Require(budget.IsSuccess(), "closure budget");
    std::shared_ptr<BudgetLedger> ledger = std::move(budget).Value();
    auto registry = AccessRegistry::Create(812, ledger, 4); Require(registry.IsSuccess(), "closure directory");
    struct Storage {
        AccessRegistry* Directory;
        std::array<std::uint64_t, 4> Data{};
        unsigned Calls = 0;
    };
    auto storage = std::make_shared<Storage>(); storage->Directory = registry.Value().get();
    const ModuleGenerationOwner owner{{2, 1}, 1}; const auto scope = MakeStaticAsyncScopeIdentity(owner);
    const std::array<AccessRange, 1> ranges{{{0, sizeof(storage->Data)}}};
    auto backing = registry.Value()->RegisterNative({owner, scope, storage->Data.data(), sizeof(storage->Data), 8, 1,
        ranges, std::make_shared<int>(1), storage,
        [](const void* p, const AccessConsumer&, std::uint32_t) -> std::uint32_t {
            auto& storage = *const_cast<Storage*>(static_cast<const Storage*>(p));
            ++storage.Calls; storage.Directory->DetachPublicationOwner(); return 1;
        }});
    Require(backing.IsSuccess(), "closure root");
    const auto bytes = ledger->Snapshot().Global.ChargedBytes;
    const AccessConsumer consumer{owner, scope, {1, 0, 1}, AccessMode::Read};
    ErrorIs(registry.Value()->Bind(backing.Value(), 1, 0, consumer, false), "access.backing_unavailable");
    ErrorIs(registry.Value()->Bind(backing.Value(), 1, 0, consumer, false), "access.backing_unavailable");
    Require(storage->Calls == 1 && ledger->Snapshot().Global.ChargedBytes == bytes,
        "closed no-session Host called Authorize again or retained failed grant charge");
}

void TestHostAdmissionLockSet() {
    struct Provider { std::mutex Mutex; bool Active = true; };
    const auto route = [](const std::shared_ptr<Provider>& p) {
        return HostAdmissionRoute{p, &p->Mutex, [](const void* p) noexcept {
            return static_cast<const Provider*>(p)->Active;
        }};
    };
    auto a = std::make_shared<Provider>(), b = std::make_shared<Provider>();
    std::array routes{route(a), route(b)};
    std::sort(routes.begin(), routes.end(), [](const auto& a, const auto& b) {
        return std::less<std::mutex*>{}(a.Mutex, b.Mutex);
    });
    { HostAdmissionGuard guard(routes); Require(guard.Active(), "ordered multiple provider guard rejected"); }
    std::swap(routes[0], routes[1]);
    { HostAdmissionGuard guard(routes); Require(!guard.Active(), "reverse provider lock order accepted"); }
    for (const auto& r : routes) { Require(r.Mutex->try_lock(), "partial-order rejection retained mutex"); r.Mutex->unlock(); }
    std::swap(routes[0], routes[1]);
    auto* second = const_cast<Provider*>(static_cast<const Provider*>(routes[1].Pin.get()));
    { std::lock_guard lock(second->Mutex); second->Active = false; }
    { HostAdmissionGuard guard(routes); Require(!guard.Active(), "closed second provider admitted lock set"); }
    for (const auto& r : routes) { Require(r.Mutex->try_lock(), "partial Active rejection retained mutex"); r.Mutex->unlock(); }
    std::array<HostAdmissionRoute, 65> excessive;
    { HostAdmissionGuard guard(excessive); Require(!guard.Active(), "provider route capacity truncated"); }
    std::cout << "Host admission guard bytes=" << sizeof(HostAdmissionGuard)
        << " route bytes=" << sizeof(HostAdmissionRoute) << " recipe bytes=" << sizeof(HostNativeClaimRecipe) << '\n';
}
void TestCanonicalBacking() {
    auto budget = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(budget.IsSuccess(), "budget creation failed");
    std::shared_ptr<BudgetLedger> ledger = std::move(budget.Value());
    auto registry = AccessRegistry::Create(811, ledger, 8);
    Require(registry.IsSuccess(), "registry creation failed");
    auto& access = *registry.Value();
    const auto baseline = ledger->Snapshot().Global.ChargedBytes;
    auto storage = std::make_shared<std::array<std::uint64_t, 8>>();
    auto code = std::make_shared<int>(1);
    const ModuleGenerationOwner owner{{1, 1}, 1};
    const auto scope = AsyncScopeIdentity::World({0, 1});
    const std::array<AccessRange, 2> partitions{{{0, 32}, {32, 64}}};
    NativeAccessBacking d{owner, scope, storage->data(), 64, 8, 1, partitions, code, storage,
        [](const void*, const AccessConsumer&, std::uint32_t) -> std::uint32_t { return 1; }};
    auto root = access.RegisterNative(d);
    Require(root.IsSuccess(), "native root rejected");
    auto overlap = d; overlap.LayoutRevision = 2;
    ErrorIs(access.RegisterNative(overlap), "access.root_overlap");
    overlap.Owner = {{3, 1}, 2};
    overlap.Scope = AsyncScopeIdentity::World({3, 1});
    ErrorIs(access.RegisterNative(overlap), "access.root_overlap");
    overlap.Owner = owner; overlap.Scope = scope;
    auto alias = access.Alias(owner, root.Value(), 8, 16);
    Require(alias.IsSuccess(), "alias rejected");
    AccessConsumer consumer{owner, scope, {1, 0, 1}, AccessMode::Write};
    auto write = access.Bind(root.Value(), 1, 0, consumer, false);
    auto aliasWrite = access.Bind(alias.Value(), 1, 0, consumer, false);
    auto other = access.Bind(root.Value(), 1, 1, consumer, false);
    Require(write && aliasWrite && other, "canonical grants rejected");
    auto independentStorage = std::make_shared<std::array<std::uint64_t, 8>>();
    auto independentDescriptor = d;
    independentDescriptor.Base = independentStorage->data();
    independentDescriptor.StorageOwner = independentStorage;
    ledger->CloseOrdinaryAdmission();
    const auto refs = independentStorage.use_count();
    auto rejected = access.RegisterNative(independentDescriptor);
    Require(!rejected && independentStorage.use_count() == refs, "budget rejection retained a native owner");
    ledger->OpenOrdinaryAdmission();
    auto independent = access.RegisterNative(independentDescriptor);
    Require(independent.IsSuccess(), "independent root rejected");
    auto independentWrite = access.Bind(independent.Value(), 1, 0, consumer, false);
    Require(independentWrite && !Conflicts(*write.Value(), *independentWrite.Value()),
            "independent roots were assigned a global conflict domain");
    independentWrite.Value().reset();
    Require(access.Release(owner, independent.Value()).IsSuccess(), "independent root release failed");
    Require(Conflicts(*write.Value(), *aliasWrite.Value()) && !Conflicts(*write.Value(), *other.Value()),
            "alias split conflict identity or disjoint partitions serialized");
    Require(aliasWrite.Value()->Range().Begin == 8 && aliasWrite.Value()->Range().End == 24,
            "alias span escaped its view");
    consumer.Mode = AccessMode::StructureWrite;
    auto structure = access.Bind(root.Value(), 1, 0, consumer, false);
    Require(structure && Conflicts(*structure.Value(), *write.Value()) && Conflicts(*structure.Value(), *other.Value()),
            "structure write did not cover all partitions");
    ErrorIs(access.Bind(alias.Value(), 1, 0, consumer, false), "access.structure_requires_root");
    consumer.Mode = AccessMode::Read;
    consumer.Scope = AsyncScopeIdentity::World({1, 1});
    ErrorIs(access.Bind(root.Value(), 1, 0, consumer, false), "access.consumer_unauthorized");
    auto cross = access.Bind(root.Value(), 1, 0, consumer, true);
    Require(cross.IsSuccess(), "Host-approved closure rejected");
    ErrorIs(access.Bind(root.Value(), 2, 0, consumer, true), "access.stale_layout");
    Require(access.Revoke(owner, alias.Value()).IsSuccess() && !write.Value()->AdmissionOpen(), "alias revoke did not revoke root");
    ErrorIs(access.Bind(root.Value(), 1, 0, consumer, true), "access.backing_unavailable");
    Require(access.Release(owner, root.Value()) && access.Release(owner, alias.Value()), "view release failed");
    ErrorIs(access.RegisterNative(overlap), "access.root_overlap"); // retained plan still owns old storage
    write.Value().reset(); aliasWrite.Value().reset(); other.Value().reset(); structure.Value().reset(); cross.Value().reset();
    Require(ledger->Snapshot().Global.ChargedBytes == baseline, "grant/root budget did not retire");
    auto replacement = access.RegisterNative(overlap);
    Require(replacement.IsSuccess() && replacement.Value() != root.Value(), "retired backing identity resurrected");
    ErrorIs(access.Release(owner, root.Value()), "access.backing_unavailable");
    Require(access.Release(owner, replacement.Value()).IsSuccess(), "replacement release failed");
    registry.Value().reset();
    Require(ledger->Snapshot().Global.ChargedBytes == 0, "directory budget remained");
}
void TestProviderContextRoutes() {
    auto budget = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(budget.IsSuccess(), "Provider route budget");
    std::shared_ptr<BudgetLedger> ledger = std::move(budget).Value();
    const ModuleGenerationOwner owner{{91, 1}, 1};
    const auto scope = MakeStaticAsyncScopeIdentity(owner);
    AsyncRuntimeGrant capability;
    capability.Scope = scope;
    capability.GrantedFeatures = AsyncHostFeatureBit(AsyncHostFeature::AccessGrant);
    capability.QueueDepth = capability.MaxAdmittedTasks = capability.MaxExecutingTasks = capability.MaxNestedDepth = 1;
    capability.WorkBudgetBytes = capability.ResultBudgetBytes = 4096;
    capability.PackageRevision = capability.DeclarationHash = capability.ManifestFingerprint = capability.PlanInputFingerprint = 1;
    capability.PolicyRevision = AsyncHostPolicyRevision;
    TestAttachHostSelection(capability);
    capability.PlanFingerprint = ComputeAsyncRuntimePlanFingerprint(owner, capability);
    auto code = std::make_shared<int>(1);
    auto registry = AccessRegistry::Create(981, ledger, 2); Require(registry.IsSuccess(), "Provider route directory");
    auto first = registry.Value()->CreateProviderSession(owner, scope, &capability, code);
    auto second = registry.Value()->CreateProviderSession(owner, scope, &capability, code);
    Require(first && second, "Provider sessions");
    const auto beforeOrdinary = ledger->Snapshot().Global.ChargedBytes;
    {
        std::array<std::shared_ptr<AccessProviderSession>, 4> ordinary;
        for (unsigned shape = 0; shape < ordinary.size(); ++shape) {
            auto ungranted = capability;
            auto fingerprintOwner = owner;
            if (shape == 1) ungranted.GrantedFeatures = 0;
            if (shape == 2) ungranted.Scope = AsyncScopeIdentity::World({0, 1});
            if (shape == 3) ++fingerprintOwner.CodeGeneration;
            ungranted.PlanFingerprint = ComputeAsyncRuntimePlanFingerprint(fingerprintOwner, ungranted);
            auto created = registry.Value()->CreateProviderSession(owner, scope, shape ? &ungranted : nullptr, code);
            Require(created.IsSuccess(), "ordinary Object consumed a public Provider index slot");
            ordinary[shape] = std::move(created).Value();
            ErrorIs(AccessRegistry::ResolveProvider(ordinary[shape]->Context()), "access.session_closed");
        }
        Require(ledger->Snapshot().Global.ChargedBytes > beforeOrdinary, "unindexed Object session was uncharged");
    }
    Require(ledger->Snapshot().Global.ChargedBytes == beforeOrdinary, "ordinary Object session budget was not returned");
    const auto context = first.Value()->Context();
    auto call = AccessRegistry::ResolveProvider(context); Require(call.IsSuccess(), "live Provider lookup");
    const auto charged = ledger->Snapshot().Global.ChargedBytes;
    ErrorIs(registry.Value()->CreateProviderSession(owner, scope, &capability, code), "access.session_capacity_exhausted");
    Require(ledger->Snapshot().Global.ChargedBytes == charged, "Provider index refusal leaked budget");
    auto storage = std::make_shared<std::array<std::uint64_t, 4>>();
    const std::array<AccessRange, 1> ranges{{{0, sizeof(*storage)}}};
    NativeAccessBacking descriptor;
    descriptor.Base = storage->data(); descriptor.ByteExtent = sizeof(*storage);
    descriptor.Alignment = 8; descriptor.LayoutRevision = 1; descriptor.Partitions = ranges;
    descriptor.StorageOwner = storage;
    descriptor.Authorize = [](const void*, const AccessConsumer&, std::uint32_t) -> std::uint32_t { return 1; };
    auto root = call.Value().RegisterProviderNative(descriptor); Require(root.IsSuccess(), "Provider register with Host identity");
    auto other = AccessRegistry::ResolveProvider(second.Value()->Context()); Require(other.IsSuccess(), "other Object session");
    ErrorIs(other.Value().Alias(owner, root.Value(), 0, sizeof(*storage)), "access.session_closed");
    ErrorIs(other.Value().Release(owner, root.Value()), "access.session_closed");
    auto alias = call.Value().Alias(owner, root.Value(), 0, sizeof(*storage)); Require(alias.IsSuccess(), "Provider alias");
    auto grant = registry.Value()->Bind(root.Value(), 1, 0, {owner, scope, {91, 1, 1}, AccessMode::Read}, false);
    Require(grant.IsSuccess(), "retained Provider root");
    first.Value()->Publish();
    ErrorIs(call.Value().Alias(owner, root.Value(), 0, sizeof(*storage)), "access.session_closed");
    ErrorIs(call.Value().RegisterProviderNative(descriptor), "access.session_closed");
    first.Value()->Prepare();
    ErrorIs(call.Value().Revoke(owner, root.Value()), "access.session_closed");
    Require(call.Value().Release(owner, alias.Value()).IsSuccess(), "quiesce only Release");
    first.Value()->Abort();
    Require(call.Value().Revoke(owner, root.Value()).IsSuccess(), "post-Abort Revoke");
    bool wrongThreadRejected = false;
    std::thread wrongThread([&] {
        auto result = AccessRegistry::ResolveProvider(context);
        auto cached = call.Value().Release(owner, root.Value());
        wrongThreadRejected = !result && result.GetError().Code() == "access.session_closed" &&
            !cached && cached.GetError().Code() == "access.session_closed";
    });
    wrongThread.join();
    Require(wrongThreadRejected, "Provider context accepted a foreign thread");
    // Lookup happened before retirement. A retained call view cannot bypass the
    // method's linearization-time check after the original session closes.
    std::thread retire([&] { first.Value()->Retire(); }); retire.join();
    ErrorIs(AccessRegistry::ResolveProvider(context), "access.session_closed");
    ErrorIs(call.Value().Release(owner, root.Value()), "access.session_closed");
    Require(!grant.Value()->AdmissionOpen() && grant.Value()->LayoutRevision() == 1, "retirement lost pinned original root");
    auto replacement = registry.Value()->CreateProviderSession(owner, scope, &capability, code);
    Require(replacement && replacement.Value()->Context() != context, "retired session slot not reusable or context revived");
    const auto expired = replacement.Value()->Context(); replacement.Value().reset();
    auto reused = registry.Value()->CreateProviderSession(owner, scope, &capability, code);
    Require(reused && reused.Value()->Context() != expired, "weak slot cleanup reused identity");
    ErrorIs(AccessRegistry::ResolveProvider(expired), "access.session_closed");
    auto parallel = AccessRegistry::Create(982, ledger, 2); Require(parallel.IsSuccess(), "parallel Host");
    auto parallelSession = parallel.Value()->CreateProviderSession(owner, scope, &capability, code);
    Require(parallelSession && AccessRegistry::ResolveProvider(parallelSession.Value()->Context()), "parallel Host route");
    ledger->CloseOrdinaryAdmission();
    ErrorIs(parallel.Value()->CreateProviderSession(owner, scope, &capability, code), "budget.admission_closed");
    ledger->OpenOrdinaryAdmission();
    registry.Value().reset();
    Require(!call.Value().ProviderAvailable(), "cached view survived Host close");
    ErrorIs(AccessRegistry::ResolveProvider(second.Value()->Context()), "access.session_closed");
    Require(AccessRegistry::ResolveProvider(parallelSession.Value()->Context()).IsSuccess(), "closing one Host closed another");
    auto restarted = AccessRegistry::Create(981, ledger, 2); Require(restarted.IsSuccess(), "restart Host directory");
    auto fresh = restarted.Value()->CreateProviderSession(owner, scope, &capability, code);
    Require(fresh && fresh.Value()->Context() != context && AccessRegistry::ResolveProvider(fresh.Value()->Context()), "restart Provider route");
    ErrorIs(AccessRegistry::ResolveProvider(context), "access.session_closed");
    auto noGrant = restarted.Value()->CreateProviderSession(owner, scope);
    Require(noGrant.IsSuccess(), "ungranted internal Object session");
    ErrorIs(AccessRegistry::ResolveProvider(noGrant.Value()->Context()), "access.session_closed");
    noGrant.Value().reset();
    auto wrongScope = capability; wrongScope.Scope = AsyncScopeIdentity::World({0, 1});
    wrongScope.PlanFingerprint = ComputeAsyncRuntimePlanFingerprint(owner, wrongScope);
    auto mismatch = restarted.Value()->CreateProviderSession(owner, scope, &wrongScope, code);
    Require(mismatch.IsSuccess(), "mismatched grant fixture");
    ErrorIs(AccessRegistry::ResolveProvider(mismatch.Value()->Context()), "access.session_closed");
    mismatch.Value().reset();
    auto nextOwner = owner; ++nextOwner.CodeGeneration;
    auto wrongGeneration = restarted.Value()->CreateProviderSession(nextOwner, scope, &capability, code);
    Require(wrongGeneration.IsSuccess(), "foreign generation grant fixture");
    ErrorIs(AccessRegistry::ResolveProvider(wrongGeneration.Value()->Context()), "access.session_closed");
}
void PrepareProviderStaticExit() {
    auto budget = BudgetLedger::Create(BudgetLedgerConfig::Defaults()); Require(budget.IsSuccess(), "static route budget");
    std::shared_ptr<BudgetLedger> ledger = std::move(budget).Value();
    auto directory = AccessRegistry::Create(983, ledger, 2); Require(directory.IsSuccess(), "static route directory");
    StaticProviderDirectory = std::move(directory).Value();
    const ModuleGenerationOwner owner{{92, 1}, 1};
    AsyncRuntimeGrant grant;
    grant.Scope = MakeStaticAsyncScopeIdentity(owner);
    grant.GrantedFeatures = AsyncHostFeatureBit(AsyncHostFeature::AccessGrant);
    grant.QueueDepth = grant.MaxAdmittedTasks = grant.MaxExecutingTasks = grant.MaxNestedDepth = 1;
    grant.WorkBudgetBytes = grant.ResultBudgetBytes = 4096;
    grant.PackageRevision = grant.DeclarationHash = grant.ManifestFingerprint = grant.PlanInputFingerprint = 1;
    grant.PolicyRevision = AsyncHostPolicyRevision;
    TestAttachHostSelection(grant);
    grant.PlanFingerprint = ComputeAsyncRuntimePlanFingerprint(owner, grant);
    auto code = std::make_shared<int>(1);
    auto session = StaticProviderDirectory->CreateProviderSession(owner, grant.Scope, &grant, code);
    Require(session.IsSuccess(), "static route session"); StaticProviderSession = std::move(session).Value();
    auto resolved = AccessRegistry::ResolveProvider(StaticProviderSession->Context()); Require(resolved.IsSuccess(), "static route resolve");
    auto storage = std::make_shared<std::array<std::uint64_t, 4>>();
    const std::array<AccessRange, 1> ranges{{{0, sizeof(*storage)}}};
    NativeAccessBacking d;
    d.Base = storage->data(); d.ByteExtent = sizeof(*storage); d.Alignment = 8; d.LayoutRevision = 1;
    d.Partitions = ranges; d.StorageOwner = storage;
    d.Authorize = [](const void*, const AccessConsumer&, std::uint32_t) -> std::uint32_t { return 1; };
    Require(resolved.Value().RegisterProviderNative(d).IsSuccess(), "static route storage");
    ProviderExitObserver.Context = StaticProviderSession->Context();
    ProviderExitObserver.Storage = storage; ProviderExitObserver.Code = code;
    ProviderExitObserver.Ledger = ledger; ProviderExitObserver.Session = StaticProviderSession;
    ProviderExitObserver.Armed = true;
}
void TestProviderCTable() {
    auto budget = BudgetLedger::Create(BudgetLedgerConfig::Defaults()); Require(budget.IsSuccess(), "C Provider budget");
    std::shared_ptr<BudgetLedger> ledger = std::move(budget).Value();
    auto directory = AccessRegistry::Create(984, ledger, 8); Require(directory.IsSuccess(), "C Provider directory");
    const ModuleGenerationOwner owner{{93, 1}, 1};
    AsyncRuntimeGrant grant;
    grant.Scope = MakeStaticAsyncScopeIdentity(owner); grant.GrantedFeatures = AsyncHostFeatureBit(AsyncHostFeature::AccessGrant);
    grant.MaxAdmittedTasks = grant.MaxExecutingTasks = grant.MaxNestedDepth = 1;
    grant.WorkBudgetBytes = grant.ResultBudgetBytes = 4096;
    grant.PackageRevision = grant.DeclarationHash = grant.ManifestFingerprint = grant.PlanInputFingerprint = 1;
    grant.PolicyRevision = AsyncHostPolicyRevision; TestAttachHostSelection(grant);
    grant.PlanFingerprint = ComputeAsyncRuntimePlanFingerprint(owner, grant);
    auto session = directory.Value()->CreateProviderSession(owner, grant.Scope, &grant, std::make_shared<int>(1));
    Require(session.IsSuccess(), "C Provider session");
    auto commandView = AccessRegistry::CommandView(*session.Value());
    Require(commandView && !commandView.Value().ProviderAvailable() && !commandView.Value().ProviderSession(),
        "Command view conferred Provider role");
    {
        auto temporary = AccessRegistry::CommandView(*session.Value());
        Require(temporary.IsSuccess(), "temporary Command view");
        auto moved = std::move(temporary).Value();
        moved.DetachPublicationOwner();
        ErrorIs(moved.BindPublicationOwner(&moved,
            [](const void*, const HostCommandAccessGrantSet&, const HostAccessPublicationProjection*) noexcept { return true; }, {}),
            "access.publication_owner_required");
    }
    Require(AccessRegistry::ResolveProvider(session.Value()->Context()).IsSuccess(),
        "temporary view destroyed the real Host");
    TyeAbiHostExtensionRequest request{};
    request.StructSize = sizeof(request); request.MinimumVersion = 1; request.MinimumStructSize = sizeof(TyeAccessProviderV1);
    request.Scope = TYE_ABI_HOST_SCOPE_OBJECT; request.InterfaceId = TYE_ACCESS_PROVIDER_INTERFACE_ID;
    request.ContractHash = TYE_ACCESS_PROVIDER_CONTRACT_HASH;
    TyeAccessProviderV1 table{}; TyeAbiModuleError error{};
    Require(QueryAccessProviderExtension(session.Value()->Context(), &request, &table, sizeof(table), &error), "C Provider query");
    Require(table.Header.Context == session.Value()->Context() && table.Header.Lifetime == TYE_ABI_HOST_EXTENSION_LIFETIME_HANDLE,
        "C Provider lifetime");
    auto unchanged = table; request.MinimumStructSize = sizeof(TyeHostTableHeaderV1) + 1;
    Require(!QueryAccessProviderExtension(session.Value()->Context(), &request, &table, sizeof(table), &error) &&
        std::memcmp(&table, &unchanged, sizeof(table)) == 0, "partial function prefix changed output");
    request.MinimumStructSize = sizeof(TyeHostTableHeaderV1);
    struct Prefix { TyeHostTableHeaderV1 Header; std::array<unsigned char, 8> Canary; } prefix{};
    prefix.Canary.fill(0x59);
    Require(QueryAccessProviderExtension(session.Value()->Context(), &request, &prefix, sizeof(prefix.Header), &error) &&
        prefix.Canary == std::array<unsigned char, 8>{0x59,0x59,0x59,0x59,0x59,0x59,0x59,0x59}, "C Provider prefix canary");
    struct Storage { std::array<std::uint64_t, 4> Data{}; unsigned Drops = 0, Policies = 0; ModuleGenerationOwner Consumer; } storage;
    const TyeAccessRangeV1 range{0, sizeof(storage.Data)};
    TyeNativeBackingV1 backing{};
    backing.StructSize = sizeof(backing); backing.PartitionCount = 1; backing.IndependencePolicy = TYE_ACCESS_INDEPENDENT_ROOT;
    backing.LayoutRevision = 1; backing.ByteExtent = sizeof(storage.Data); backing.Alignment = alignof(std::uint64_t);
    backing.Base = storage.Data.data(); backing.Partitions = &range; backing.StorageOwner = &storage;
    backing.DropStorageOwner = [](void* p) { ++static_cast<Storage*>(p)->Drops; };
    backing.Authorize = [](const void* p, const TyeAccessConsumerV1* value, std::uint32_t partition) -> std::uint32_t {
        auto& storage = *const_cast<Storage*>(static_cast<const Storage*>(p)); ++storage.Policies;
        storage.Consumer = {{value->Owner.Module.Index, value->Owner.Module.Generation}, value->Owner.CodeGeneration};
        return value->StructSize == sizeof(*value) && value->RequestedMode == 0 && partition == 0;
    };
    TyeBacking token{71,72,73}, sentinel = token;
    backing.Flags = 1;
    Require(!table.RegisterNative(table.Header.Context, &backing, &token, &error) &&
        std::memcmp(&token, &sentinel, sizeof(token)) == 0 && !storage.Drops, "C Provider failed registration transferred owner/output");
    backing.Flags = 0;
    ledger->CloseOrdinaryAdmission();
    Require(!table.RegisterNative(table.Header.Context, &backing, &token, &error) && !storage.Drops &&
        std::memcmp(&token, &sentinel, sizeof(token)) == 0, "C Provider budget failure transferred owner");
    ledger->OpenOrdinaryAdmission();
    Require(table.RegisterNative(table.Header.Context, &backing, &token, &error), "C Provider native registration");
    auto bound = directory.Value()->Bind({token.Index,token.Generation,token.Provider}, 1, 0,
        {owner, grant.Scope, {93,1,1}, AccessMode::Read}, false);
    Require(bound && storage.Policies == 1 && storage.Consumer == owner, "C Provider Host consumer identity");
    TyeBacking alias{}; Require(table.Alias(table.Header.Context, token, 0, sizeof(storage.Data), &alias, &error), "C Provider alias");
    session.Value()->Publish(); session.Value()->Prepare();
    Require(!table.Revoke(table.Header.Context, token, &error) && table.Release(table.Header.Context, alias, &error), "C Provider quiesce cleanup");
    session.Value()->Abort();
    Require(table.Revoke(table.Header.Context, token, &error) && !bound.Value()->AdmissionOpen() && !storage.Drops,
        "C Provider Revoke must close future admission without destroying retained storage");
    Require(!directory.Value()->Bind({token.Index, token.Generation, token.Provider}, 1, 0,
        {owner, grant.Scope, {93,2,1}, AccessMode::Read}, false), "C Provider revoked backing accepted new Bind");
    session.Value()->Prepare(); session.Value()->Abort();
    Require(!bound.Value()->AdmissionOpen(), "Provider Abort revived explicitly revoked backing");
    session.Value()->Retire();
    Require(!table.Release(table.Header.Context, token, &error) && !storage.Drops, "C Provider retire lost admitted root");
    bound.Value().reset(); Require(storage.Drops == 1, "C Provider storage did not drop once");
    directory.Value().reset(); session.Value().reset();
    ErrorIs(commandView.Value().RegisterProviderNative(backing), "access.session_closed");
    Require(!commandView.Value().Bind({token.Index,token.Generation,token.Provider}, 1, 0,
        {owner, grant.Scope, {93,1,1}, AccessMode::Read}, false), "retained Command view revived Host");
    Require(!table.Release(table.Header.Context, token, &error) && storage.Drops == 1, "C Provider cached table after Host exit");
}
void TestInvalidAndReentrantPolicy() {
    auto budget = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(budget.IsSuccess(), "budget creation failed");
    std::shared_ptr<BudgetLedger> ledger = std::move(budget.Value());
    auto registry = AccessRegistry::Create(812, ledger, 4);
    Require(registry.IsSuccess(), "registry creation failed");
    struct Policy {
        AccessRegistry* Registry; AccessBackingHandle Handle; ModuleGenerationOwner Owner;
        std::shared_ptr<std::array<std::uint64_t, 8>> Storage;
    };
    const ModuleGenerationOwner owner{{2, 1}, 1};
    auto storage = std::make_shared<std::array<std::uint64_t, 8>>();
    auto policy = std::make_shared<Policy>(Policy{registry.Value().get(), {}, owner, storage});
    auto pin = std::make_shared<int>(1);
    std::array<AccessRange, 2> ranges{{{0, 40}, {32, 64}}};
    NativeAccessBacking d{owner, AsyncScopeIdentity::World({0, 1}), storage->data(), 64, 8, 1, ranges,
        pin, policy, [](const void* p, const AccessConsumer&, std::uint32_t) -> std::uint32_t {
            auto& policy = *static_cast<const Policy*>(p);
            static_cast<void>(policy.Registry->Revoke(policy.Owner, policy.Handle));
            return 1;
        }};
    const auto before = ledger->Snapshot().Global.ChargedBytes;
    ErrorIs(registry.Value()->RegisterNative(d), "access.partition_overlap");
    Require(ledger->Snapshot().Global.ChargedBytes == before, "invalid registration changed budget");
    ranges[0].End = 32;
    auto root = registry.Value()->RegisterNative(d);
    Require(root.IsSuccess(), "valid policy root failed"); policy->Handle = root.Value();
    AccessConsumer consumer{owner, d.Scope, {1, 0, 1}, AccessMode::Read};
    const auto registered = ledger->Snapshot().Global.ChargedBytes;
    ErrorIs(registry.Value()->Bind(root.Value(), 1, 0, consumer, false), "access.backing_unavailable");
    Require(ledger->Snapshot().Global.ChargedBytes == registered, "revoked authorization leaked grant budget");
    Require(registry.Value()->Release(owner, root.Value()).IsSuccess(), "policy root failed to release");
}
void TestPartitionLimitAndRetainedLifetime() {
    auto created = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(created.IsSuccess(), "budget creation failed");
    std::shared_ptr<BudgetLedger> ledger = std::move(created.Value());
    std::weak_ptr<BudgetLedger> weakLedger = ledger;
    auto registry = AccessRegistry::Create(813, ledger, 4);
    Require(registry.IsSuccess(), "registry creation failed");
    auto storage = std::make_shared<std::array<std::uint64_t, 65>>();
    auto code = std::make_shared<int>(7);
    std::weak_ptr<const void> weakStorage = storage, weakCode = code;
    std::array<AccessRange, 65> ranges;
    for (std::size_t i = 0; i < ranges.size(); ++i) ranges[i] = {i * 8, (i + 1) * 8};
    const ModuleGenerationOwner owner{{4, 1}, 1};
    NativeAccessBacking d{owner, AsyncScopeIdentity::World({4, 1}), storage->data(),
        sizeof(*storage), 8, 1, ranges, code, storage,
        [](const void*, const AccessConsumer&, std::uint32_t) -> std::uint32_t { return 1; }};
    const auto before = ledger->Snapshot().Global.ChargedBytes;
    const auto refs = storage.use_count();
    ErrorIs(registry.Value()->RegisterNative(d), "access.invalid_descriptor");
    Require(ledger->Snapshot().Global.ChargedBytes == before && storage.use_count() == refs,
            "65 partitions transferred owner or retained budget");
    d.Partitions = std::span(ranges).first(64);
    auto root = registry.Value()->RegisterNative(d);
    Require(root.IsSuccess(), "64 legal partitions were rejected or failed registration published");
    AccessConsumer consumer{owner, d.Scope, {1, 0, 1}, AccessMode::Read};
    auto grant = registry.Value()->Bind(root.Value(), 1, 63, consumer, false);
    Require(grant && grant.Value()->Range().Begin == 63 * 8 && grant.Value()->Range().End == 64 * 8,
            "last legal partition was truncated");
    ErrorIs(registry.Value()->Bind(root.Value(), 1, 64, consumer, false), "access.stale_layout");
    d = {}; storage.reset(); code.reset();
    registry.Value().reset();
    Require(!weakStorage.expired() && !weakCode.expired() && grant.Value()->LayoutRevision() == 1,
            "directory destruction invalidated retained grant storage or code");
    Require(ledger->Snapshot().Global.ChargedBytes > 0, "retained grant lost budget accounting");
    ledger.reset();
    Require(!weakLedger.expired(), "retained grant lost Host budget lifetime");
    auto observation = weakLedger.lock();
    grant.Value().reset();
    Require(weakStorage.expired() && weakCode.expired() && observation->Snapshot().Global.ChargedBytes == 0,
            "last grant did not retire storage, code and reservations");
    observation.reset();
    Require(weakLedger.expired(), "directory/root retained Host budget after final exit");
}
void TestHostDirectoryOwner() {
    auto created = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(created.IsSuccess(), "budget creation failed");
    std::shared_ptr<BudgetLedger> ledger = std::move(created.Value());
    EventLog events;
    auto worlds = std::make_unique<WorldManager>(events);
    Require(!worlds->Accesses(), "unbound manager exposed access directory");
    ledger->CloseOrdinaryAdmission();
    Require(!worlds->BindHostAccessRegistry(0x100000000ull, ledger) && !worlds->Accesses(),
            "failed Host binding published directory");
    ledger->OpenOrdinaryAdmission();
    Require(worlds->BindHostAccessRegistry(0x100000000ull, ledger).IsSuccess(), "Host binding failed");
    auto* directory = worlds->Accesses();
    Require(worlds->BindHostAccessRegistry(0x100000000ull, ledger) && worlds->Accesses() == directory,
            "idempotent Host bind replaced directory");
    ErrorIs(worlds->BindHostAccessRegistry(0x200000000ull, ledger), "access.host_rebind_rejected");
    auto alternate = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(alternate.IsSuccess(), "alternate ledger creation failed");
    std::shared_ptr<BudgetLedger> alternateLedger = std::move(alternate.Value());
    ErrorIs(worlds->BindHostAccessRegistry(0x100000000ull, alternateLedger), "access.host_rebind_rejected");
    auto a = worlds->CreateWorld("A", ValidationMode::Safe);
    auto b = worlds->CreateWorld("B", ValidationMode::Safe);
    Require(a && b && worlds->Accesses() == directory, "World creation split Host directory");
    auto storage = std::make_shared<std::array<std::uint64_t, 4>>();
    const std::array<AccessRange, 1> partitions{{{0, sizeof(*storage)}}};
    const ModuleGenerationOwner owner{{6, 1}, 1};
    NativeAccessBacking d{owner, AsyncScopeIdentity::World(a.Value()), storage->data(), sizeof(*storage),
        8, 1, partitions, std::make_shared<int>(1), storage,
        [](const void*, const AccessConsumer&, std::uint32_t) -> std::uint32_t { return 1; }};
    auto root = directory->RegisterNative(d);
    Require(root.IsSuccess(), "Host root failed");
    auto duplicate = d; duplicate.Owner = {{7, 1}, 1}; duplicate.Scope = AsyncScopeIdentity::World(b.Value());
    ErrorIs(worlds->Accesses()->RegisterNative(duplicate), "access.root_overlap");
    AccessConsumer consumer{owner, d.Scope, {1, 0, 1}, AccessMode::Read};
    auto grant = directory->Bind(root.Value(), 1, 0, consumer, false);
    Require(grant.IsSuccess(), "Host grant failed");
    const auto oldFootprint = grant.Value()->Footprint()[0].Key;
    worlds.reset(); // Static-linked harness only, not a StartMethod unload proof.
    WorldManager restarted(events);
    Require(restarted.BindHostAccessRegistry(0x200000000ull, ledger).IsSuccess(),
            "next Host token directory failed");
    auto next = restarted.Accesses()->RegisterNative(d);
    Require(next && next.Value().Provider != root.Value().Provider, "new Host reused surviving grant namespace");
    auto nextGrant = restarted.Accesses()->Bind(next.Value(), 1, 0, consumer, false);
    Require(nextGrant && nextGrant.Value()->Footprint()[0].Key != oldFootprint,
            "new Host canonical identity collided with retained grant");
    grant.Value().reset();
}
struct SessionFixture {
    explicit SessionFixture(BudgetLedger* ledger) : PlanBudget(std::make_shared<ModulePlanBudgetState>()) {
        PlanBudget->Ledger = ledger; PlanBudget->Policy = ledger->Config();
    }
    std::shared_ptr<ModulePlanBudgetState> PlanBudget;
    std::shared_ptr<AccessProviderSession> Session;
    TyeAbiGenerationOwner Owner{};
    bool ProbeProvider = false;
    unsigned ConstructQueries = 0, BindQueries = 0, BindCalls = 0;
    unsigned RestoreQueries = 0, StorageDrops = 0, CaptureCalls = 0;
    std::string Calls;
    bool RegisterStorage = false;
    std::array<std::uint64_t, 4> Storage{};
    TyeBacking Backing{};
    TyeAbiHostExtensionQueryApi SavedQuery{};
    CAbiObjectHostServices* SavedServices = nullptr;
    TyeAccessProviderV1 Provider{};
    static TyeAbiHostExtensionRequest ProviderRequest() {
        TyeAbiHostExtensionRequest request{};
        request.StructSize = sizeof(request); request.MinimumVersion = 1;
        request.MinimumStructSize = sizeof(TyeAccessProviderV1);
        request.Scope = TYE_ABI_HOST_SCOPE_OBJECT; request.InterfaceId = TYE_ACCESS_PROVIDER_INTERFACE_ID;
        request.ContractHash = TYE_ACCESS_PROVIDER_CONTRACT_HASH;
        return request;
    }
    bool FailPrepare = false, FailAbort = false;
    bool FailConstruct = false, FailBind = false;
    TypeId LauncherType = 0;
    TypeId RequiredPort = 0;
    TypeId ExportPort = 0;
    bool ExportFromChild = false;
    std::array<TyePlanHostV1, 2> ExportHosts{};
    TyePlanCommandV2 Command{};
    TyePlanExportV1 Export{};
    TyePlanHostV1 PlanHost{};
    bool ProbeCommandBind = false;
    bool EmitCommand = false;
    unsigned SnapshotReleases = 0;
    unsigned CommandBinds = 0, CommandRuns = 0;
    TyeAccessBindV1 AccessBind{};
    TyeAccessGrant AccessGrant{};
    unsigned CommitFailures = 0, Commits = 0, Destroys = 0;
    ControlDescriptorSnapshot Descriptor(TypeId type) {
        Command = {}; Command.StructSize = sizeof(Command); Command.DescriptorVersion = TYE_PLAN_COMMAND_VERSION;
        Command.ContractHash = TYE_PLAN_COMMAND_HASH; Command.Identity = {type, 0, 1};
        PlanHost = {sizeof(PlanHost), 1, TYE_PLAN_HOST_HASH, type, 0, {"AccessSession", 13}, 0, 0};
        Command.Name = {"Boundary", 8};
        Command.Context = this;
        Command.Bind = [](void* p, const TyeAbiCommandBindHostApi* host, TyeAbiModuleError* error) -> std::uint32_t {
            auto& self = *static_cast<SessionFixture*>(p);
            if (!self.ProbeCommandBind) return 1;
            ++self.CommandBinds;
            auto query = ProviderRequest(); query.Scope = TYE_ABI_HOST_SCOPE_COMMAND_BIND;
            query.MinimumStructSize = sizeof(TyeAccessBindV1); query.InterfaceId = TYE_ACCESS_BIND_INTERFACE_ID;
            query.ContractHash = TYE_ACCESS_BIND_CONTRACT_HASH;
            auto incompatible = query; ++incompatible.ContractHash;
            TyeAccessBindV1 rejected{}; const auto untouchedTable = rejected;
            if (host->Extensions.QueryExtension(host->Extensions.Context, &incompatible, &rejected, sizeof(rejected), error) ||
                std::memcmp(&rejected, &untouchedTable, sizeof(rejected))) return 0;
            std::array<unsigned char, sizeof(TyeAccessBindV1)> prefix; prefix.fill(0xcc);
            auto headerOnly = query; headerOnly.MinimumStructSize = sizeof(TyeHostTableHeaderV1);
            if (!host->Extensions.QueryExtension(host->Extensions.Context, &headerOnly, prefix.data(),
                    sizeof(TyeHostTableHeaderV1), error) ||
                !std::all_of(prefix.begin() + sizeof(TyeHostTableHeaderV1), prefix.end(), [](auto v) { return v == 0xcc; })) return 0;
            if (!host->Extensions.QueryExtension(host->Extensions.Context, &query, &self.AccessBind, sizeof(self.AccessBind), error)) return 0;
            TyeAccessRequestV1 request{}; request.StructSize = sizeof(request);
            request.Backing = self.Backing;
            TyeAccessGrant untouched{17, 19, 23}; const auto saved = untouched;
            if (self.AccessBind.Bind(self.AccessBind.Header.Context, &request, &untouched, error) ||
                std::memcmp(&untouched, &saved, sizeof(saved))) return 0;
            bool foreignAccepted = false;
            std::thread foreign([&] {
                TyeAbiModuleError localError{};
                foreignAccepted = self.AccessBind.Bind(self.AccessBind.Header.Context, &request, &untouched, &localError) != 0;
            });
            foreign.join();
            if (foreignAccepted || std::memcmp(&untouched, &saved, sizeof(saved))) return 0;
            request.Backing = self.Backing; request.LayoutRevision = 1;
            return self.AccessBind.Bind(self.AccessBind.Header.Context, &request, &self.AccessGrant, error);
        };
        Command.Run = [](void* p, const TyeAbiCommandRunHostApi*) -> TyeAbiCommandResult {
            ++static_cast<SessionFixture*>(p)->CommandRuns;
            TyeAbiCommandResult result{}; result.StructSize = sizeof(result); result.Status = TYE_ABI_COMMAND_SUCCESS; return result;
        };
        ControlDescriptorSnapshot d;
        d.Type = type; d.Name = "AccessSessionFixture";
        d.Scope = abi::ObjectScope::Static; d.Size = sizeof(std::uint64_t); d.Alignment = alignof(std::uint64_t);
        auto& c = d.CAbiLifecycle;
        c.StructSize = sizeof(c); c.InterfaceVersion = 2;
        c.ContractHash = TYE_OBJECT_LIFECYCLE_V2_HASH; c.Context = this;
        c.Construct = [](void* p, void*, std::uint64_t, const TyeAbiObjectHostContext* host, TyeAbiModuleError* error) -> std::uint32_t {
            static_cast<SessionFixture*>(p)->Session = world_test::AccessSessionFromHost(*host);
            static_cast<SessionFixture*>(p)->Owner = host->Owner;
            auto& self = *static_cast<SessionFixture*>(p);
            self.Calls += 'C';
            if (self.ProbeProvider) {
                self.SavedQuery = host->Extensions;
                const auto request = ProviderRequest();
                self.ConstructQueries += host->Extensions.QueryExtension(host->Extensions.Context,
                    &request, &self.Provider, sizeof(self.Provider), error);
            }
            const auto launcher = static_cast<SessionFixture*>(p)->LauncherType;
            if (launcher) {
                TyeAbiHostPortRegistration port{};
                port.StructSize = sizeof(port); port.Scope = static_cast<std::uint8_t>(abi::ObjectScope::Static);
                port.Multiplicity = static_cast<std::uint8_t>(abi::HostPortMultiplicity::Multiple);
                port.Port = launcher + 100; port.ProviderObject = launcher; port.World = host->World;
                port.ContractVersion = port.CommandFormatVersion = 1;
                port.ContractHash = port.CommandFormatHash = 1; port.Owner = host->Owner;
                TyeAbiOpaqueHandle token{};
                if (!host->Ports.Register(host->Ports.Context, &port, &token, error)) return 0;
            }
            if (self.RequiredPort) {
                TyeAbiHostPortConnection connection{};
                connection.StructSize = sizeof(connection);
                connection.Scope = static_cast<std::uint8_t>(abi::ObjectScope::Static);
                connection.Policy = static_cast<std::uint8_t>(abi::LauncherBindingPolicy::Required);
                connection.Port = self.RequiredPort; connection.World = {TYE_ABI_INVALID_INDEX, 0}; connection.Owner = host->Owner;
                connection.ContractVersion = connection.CommandFormatVersion = 1;
                connection.ContractHash = connection.CommandFormatHash = 1;
                TyeAbiOpaqueHandle token{};
                if (!host->Ports.Connect(host->Ports.Context, &connection, &token, error)) return 0;
            }
            return !static_cast<SessionFixture*>(p)->FailConstruct;
        };
        c.Destroy = [](void* p, void*) {
            auto& self = *static_cast<SessionFixture*>(p); ++self.Destroys; self.Calls += 'D';
        };
        c.Bind = [](void* p, void*, const TyeAbiObjectHostContext* host, TyeAbiModuleError* error) -> std::uint32_t {
            auto& self = *static_cast<SessionFixture*>(p); ++self.BindCalls; self.Calls += 'B';
            if (self.ProbeProvider) {
                self.SavedServices = static_cast<CAbiObjectHostServices*>(host->Resources.Context);
                const auto request = ProviderRequest();
                self.BindQueries += host->Extensions.QueryExtension(host->Extensions.Context,
                    &request, &self.Provider, sizeof(self.Provider), error);
                if (self.RegisterStorage && self.BindQueries) {
                    const TyeAccessRangeV1 range{0, sizeof(self.Storage)};
                    TyeNativeBackingV1 storage{};
                    storage.StructSize = sizeof(storage); storage.PartitionCount = 1;
                    storage.IndependencePolicy = TYE_ACCESS_INDEPENDENT_ROOT;
                    storage.LayoutRevision = 1; storage.ByteExtent = sizeof(self.Storage);
                    storage.Alignment = alignof(std::uint64_t); storage.Base = self.Storage.data();
                    storage.Partitions = &range; storage.StorageOwner = &self;
                    storage.DropStorageOwner = [](void* p) { ++static_cast<SessionFixture*>(p)->StorageDrops; };
                    storage.Authorize = [](const void*, const TyeAccessConsumerV1*, std::uint32_t) -> std::uint32_t { return 1; };
                    if (!self.Provider.RegisterNative(self.Provider.Header.Context, &storage, &self.Backing, error)) return 0;
                }
            }
            return !self.FailBind;
        };
        c.Restore = [](void* p, void*, const TyeAbiStateReader*, TyeAbiModuleError* error) -> std::uint32_t {
            auto& self = *static_cast<SessionFixture*>(p); self.Calls += 'R';
            if (self.ProbeProvider) {
                const auto request = ProviderRequest(); auto output = self.Provider;
                self.RestoreQueries += self.SavedQuery.QueryExtension(self.SavedQuery.Context,
                    &request, &output, sizeof(output), error);
            }
            return 1;
        };
        c.Capture = [](void*, const void*, TyeAbiStateWriter*, TyeAbiModuleError*) -> std::uint32_t { return 1; };
        d.Plan = {TYE_PLAN_ROLE_PLAN, TYE_PLAN_OBJECT_CONTROL, type, {}};
        d.Plan.Budget = PlanBudget;
        d.Plan.Protocol.GetSource = [](void* p, std::uint32_t, std::uint64_t, void*,
            const TyeAbiHostExtensionRequest* request, void* output, std::uint32_t capacity,
            TyeAbiModuleError*) -> std::uint32_t {
            if (!TyeValidatePlanSourceRequestV1(request, output, capacity)) return 0;
            auto* out = static_cast<TyeObjectPlanSourceV1*>(output);
            static_cast<SessionFixture*>(p)->Calls += 'G';
            *out = {}; out->Header = {sizeof(*out), 1, TYE_MODULE_PLAN_SOURCE_ID,
                TYE_MODULE_PLAN_SOURCE_HASH, TYE_ABI_HOST_SCOPE_OBJECT, TYE_PROTOCOL_LIFETIME_OBJECT, p};
            out->Snapshot = [](void* p, std::uint32_t version, std::uint64_t hash,
                TyePlanViewV1* plan, std::uint32_t bytes, TyeAbiModuleError*) -> std::uint32_t {
                if (!plan || bytes < sizeof(*plan) || version != 1 || hash != TYE_PLAN_VIEW_HASH) return 0;
                *plan = {}; plan->StructSize = sizeof(*plan); plan->InterfaceVersion = 1;
                plan->ContractHash = TYE_PLAN_VIEW_HASH; plan->Revision = 1;
                auto& self = *static_cast<SessionFixture*>(p);
                plan->Hosts = &self.PlanHost; plan->HostCount = 1;
                if (self.ProbeCommandBind || self.EmitCommand) { plan->Commands = &self.Command; plan->CommandCount = 1; }
                if (self.ExportPort) {
                    if (self.ExportFromChild) {
                        self.ExportHosts = {self.PlanHost, self.PlanHost};
                        self.ExportHosts[1].LocalHost = 2;
                        self.ExportHosts[1].ParentHost = self.PlanHost.LocalHost;
                        self.Command.Identity.Host = 2;
                        plan->Hosts = self.ExportHosts.data(); plan->HostCount = 2;
                    }
                    self.Export = {}; self.Export.StructSize = sizeof(self.Export);
                    self.Export.Version = 1; self.Export.ContractHash = TYE_PLAN_EXPORT_HASH;
                    self.Export.SourceHost = self.Command.Identity.Host; self.Export.Port = self.ExportPort;
                    self.Export.Command = self.Command.Identity; self.Export.Name = {"Boundary", 8};
                    plan->Commands = &self.Command; plan->CommandCount = 1;
                    plan->Exports = &self.Export; plan->ExportCount = 1;
                }
                plan->Name = {"AccessSession", 13}; return 1;
            };
            out->ReleaseSnapshot = [](void* p, const TyePlanViewV1*) { ++static_cast<SessionFixture*>(p)->SnapshotReleases; };
            return 1;
        };
        d.Plan.Protocol.Header.Context = this;
        c.PrepareQuiesce = [](void* p, void*, const TyeAbiObjectQuiesceContext*, TyeAbiModuleError*) -> std::uint32_t {
            return !static_cast<SessionFixture*>(p)->FailPrepare;
        };
        c.AbortQuiesce = [](void* p, void*, TyeAbiOpaqueHandle, TyeAbiModuleError*) -> std::uint32_t {
            return !static_cast<SessionFixture*>(p)->FailAbort;
        };
        c.CommitQuiesce = [](void* p, void*, TyeAbiOpaqueHandle, TyeAbiModuleError*) -> std::uint32_t {
            auto& self = *static_cast<SessionFixture*>(p); ++self.Commits;
            if (self.CommitFailures) { --self.CommitFailures; return 0; }
            return 1;
        };
        return d;
    }
};
void TestStaticUninstallPreservesWorldCommand() {
    auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(made.IsSuccess(), "scope retirement ledger failed");
    auto ledger = std::shared_ptr<BudgetLedger>(std::move(made).Value());
    EventLog events;
    SessionFixture statics(ledger.get()), local(ledger.get());
    statics.EmitCommand = local.EmitCommand = true;
    WorldManager worlds(events);
    Require(worlds.BindHostAccessRegistry(99012, ledger).IsSuccess(), "scope retirement Host directory failed");
    const ModuleGenerationOwner owner{{100, 1}, 1};
    auto world = worlds.CreateWorld("scope-retirement", ValidationMode::Safe, WorldModuleMode::Manual);
    Require(world && worlds.InstallStaticModuleBinding(owner) && worlds.InstallModuleBinding(world.Value(), owner),
        "scope retirement installations failed");
    auto pin = std::make_shared<int>(1);
    auto localDescriptor = local.Descriptor(99011);
    localDescriptor.Scope = abi::ObjectScope::World;
    Require(worlds.AttachStaticControl({owner, {}, statics.Descriptor(99010), pin}) &&
        worlds.AttachLocalControl(world.Value(), {owner, {}, localDescriptor, pin}),
        "scope retirement actual C Object construction failed");
    const auto findWorldUnit = [&](const auto& plan) -> std::shared_ptr<const RuntimePlanUnit> {
        for (const auto& unit : plan->Units())
            if (unit->Publication().World == world.Value()) return unit;
        return {};
    };
    auto before = worlds.BuildRuntimePlanSnapshot(1, ledger.get());
    Require(before.IsSuccess(), "scope retirement initial snapshot failed");
    auto original = findWorldUnit(before.Value());
    Require(bool(original), "scope retirement World Command unit missing");
    Executor executor;
    const auto run = [&](CompiledExecutionGraph& graph) {
        const auto scope = worlds.ScopeOf(world.Value());
        const auto provider = worlds.ScopeProvider();
        return executor.Execute(graph, ScopeExecutionSnapshot({
            {scope, provider.Query(provider.Context, scope)}}));
    };
    auto compiled = executor.Compile(original->Commands(), AmbiguousAccessPolicy::Reject);
    Require(compiled.IsSuccess(), "scope retirement World Command compile failed");
    const auto initialReport = run(compiled.Value());
    if (initialReport.Failed) for (const auto& issue : initialReport.Issues)
        std::cerr << issue.Result.Code() << ':' << issue.Result.Message() << '\n';
    Require(initialReport.Failed == 0 && local.CommandRuns == 1,
        "scope retirement initial C World Command did not run");
    auto removal = worlds.PrepareStaticUninstall(owner);
    Require(removal && worlds.BuildCandidatePlan(removal.Value(), ledger.get()) &&
        worlds.Commit(removal.Value()) && worlds.Retire(removal.Value()),
        "scope retirement Static uninstall failed");
    worlds.Cancel(removal.Value());
    Require(worlds.Retire(removal.Value()), "Repeated Static retirement did not remain complete");
    Require(!worlds.HasStaticModuleBinding(owner) && worlds.HasModuleBinding(world.Value(), owner) &&
        local.Session->AdmissionOpen() && local.Destroys == 0 && statics.Destroys == 1,
        "Static uninstall changed the remaining World installation or Object session");
    auto after = worlds.BuildRuntimePlanSnapshot(2, ledger.get());
    Require(after && findWorldUnit(after.Value()), "scope retirement remaining World snapshot failed");
    const auto report = run(compiled.Value());
    if (report.Failed) for (const auto& issue : report.Issues)
        std::cerr << issue.Result.Code() << ':' << issue.Result.Message() << '\n';
    Require(!report.CoreFatal && report.Failed == 0 && local.CommandRuns == 2,
        "Static uninstall closed the actual surviving C World Command lifetime cell");
    auto fresh = executor.Compile(findWorldUnit(after.Value())->Commands(), AmbiguousAccessPolicy::Reject);
    Require(fresh && run(fresh.Value()).Failed == 0 && local.CommandRuns == 3,
        "Remaining World Command did not recover in a fresh compiled snapshot");
}

// Trusted Host snapshots exercise the real Object factory, not loader negotiation.
void TestObjectProviderQueryWindow() {
    auto created = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(created.IsSuccess(), "Object Provider budget");
    std::shared_ptr<BudgetLedger> ledger = std::move(created).Value();
    EventLog events;
    SessionFixture control(ledger.get()), system(ledger.get()), absent(ledger.get()), late(ledger.get()), noFeature(ledger.get()), failed(ledger.get());
    WorldManager worlds(events);
    Require(worlds.BindHostAccessRegistry(985, ledger).IsSuccess(), "Object Provider directory");
    const ModuleGenerationOwner owner{{94, 1}, 1};
    ModuleDescriptorSnapshot module;
    module.AsyncPresent = true;
    module.Async.PackageRevision = 1;
    module.Async.DeclarationHash = module.Async.ManifestFingerprint = module.Async.PlanInputFingerprint = 1;
    auto& grant = module.Async.Grant;
    grant.GrantedFeatures = AsyncHostFeatureBit(AsyncHostFeature::AccessGrant);
    TestAttachHostSelection(grant);
    grant.MaxAdmittedTasks = grant.MaxExecutingTasks = grant.MaxNestedDepth = 1;
    grant.WorkBudgetBytes = grant.ResultBudgetBytes = 4096;
    auto pin = std::make_shared<int>(1);
    Require(worlds.InstallStaticModuleBinding(owner, module, pin).IsSuccess(), "Object Provider metadata");
    control.ProbeProvider = system.ProbeProvider = absent.ProbeProvider = late.ProbeProvider =
        noFeature.ProbeProvider = failed.ProbeProvider = true;
    Require(worlds.AttachStaticControl({owner, {}, control.Descriptor(9851), pin}).IsSuccess(), "Provider Control attach");
    const auto object = system.Descriptor(9852);
    SystemDescriptorSnapshot sys;
    sys.Type = object.Type; sys.Name = object.Name; sys.Size = object.Size; sys.Alignment = object.Alignment;
    sys.CAbiLifecycle = object.CAbiLifecycle;
    sys.Plan = object.Plan; sys.Plan.Kind = TYE_PLAN_OBJECT_SYSTEM;
    auto world = worlds.CreateWorld("Provider.Window", ValidationMode::Safe, WorldModuleMode::Manual);
    Require(world && worlds.AttachLocalSystem(world.Value(), {owner, {}, sys, pin}), "Provider World System attach");
    for (auto* fixture : {&control, &system}) {
        Require(!fixture->ConstructQueries && fixture->BindCalls == 1 && fixture->BindQueries == 1 &&
            fixture->Provider.Header.Context == fixture->Session->Context(), "Provider query did not use actual Bind session");
        const auto request = SessionFixture::ProviderRequest(); TyeAbiModuleError error{};
        auto output = fixture->Provider;
        Require(!fixture->SavedQuery.QueryExtension(fixture->SavedQuery.Context, &request, &output, sizeof(output), &error) &&
            std::memcmp(&output, &fixture->Provider, sizeof(output)) == 0, "Provider Query escaped Bind window");
        Require(AccessRegistry::ResolveProvider(fixture->Provider.Header.Context).IsSuccess(), "cached Provider lost HANDLE lifetime");
        TyeAbiHostExtensionQueryApi previous{};
        const auto* savedHost = &ObjectHostContext(*fixture->SavedServices);
        {
            ObjectHostBindWindow original(savedHost);
            previous = savedHost->Extensions;
            Require(previous.QueryExtension(previous.Context, &request, &output, sizeof(output), &error), "Original Object query window.");
        }
        {
            ObjectHostBindWindow reused(savedHost);
            const auto fresh = savedHost->Extensions;
            const auto unchanged = output;
            Require(!previous.QueryExtension(previous.Context, &request, &output, sizeof(output), &error) &&
                !std::memcmp(&output, &unchanged, sizeof(output)), "Old Object query revived during a new Bind window.");
            Require(fresh.QueryExtension(fresh.Context, &request, &output, sizeof(output), &error), "Fresh Object query lost Provider access.");
            {
                ObjectHostBindWindow nested(savedHost);
                Require(!fresh.QueryExtension(fresh.Context, &request, &output, sizeof(output), &error) &&
                    !std::memcmp(&output, &unchanged, sizeof(output)), "Parent Object query entered a nested callback.");
            }
            Require(fresh.QueryExtension(fresh.Context, &request, &output, sizeof(output), &error), "Object query parent window was not restored.");
            {
                ResourceLoadInvocation differentCallback{};
                HostCallbackContext<ResourceLoadInvocation> nested(differentCallback, AllocateHostInvocationIdentity());
                Require(!fresh.QueryExtension(fresh.Context, &request, &output, sizeof(output), &error) &&
                    !std::memcmp(&output, &unchanged, sizeof(output)), "A Resource callback inherited its parent Object query.");
                Require(AccessRegistry::ResolveProvider(fixture->Provider.Header.Context).IsSuccess(),
                    "Callback isolation revoked the original Provider HANDLE lifetime.");
            }
            Require(fresh.QueryExtension(fresh.Context, &request, &output, sizeof(output), &error), "Object query lost authority after a different callback type returned.");
        }
    }
    Require(system.Session->Scope() == AsyncScopeIdentity::World(world.Value()) &&
        control.Session->Scope() == MakeStaticAsyncScopeIdentity(owner), "factory scope mismatch");
    // A different code generation cannot borrow the known generation's feature.
    auto absentWorld = worlds.CreateWorld("Provider.Absent", ValidationMode::Safe, WorldModuleMode::Manual);
    auto absentDescriptor = absent.Descriptor(9853); absentDescriptor.Scope = abi::ObjectScope::World;
    Require(absentWorld && worlds.AttachLocalControl(absentWorld.Value(), {{owner.Module, 2}, {}, absentDescriptor, pin}),
        "ungranted generation attach");
    Require(absent.BindCalls == 1 && !absent.BindQueries && !AccessRegistry::ResolveProvider(absent.Session->Context()), "generation grant borrowed");
    const ModuleGenerationOwner lateOwner{{95, 1}, 1};
    Require(worlds.InstallStaticModuleBinding(lateOwner).IsSuccess() &&
        worlds.AttachStaticControl({lateOwner, {}, late.Descriptor(9854), pin}), "placeholder metadata attach");
    Require(worlds.InstallStaticModuleBinding(lateOwner, module, pin).IsSuccess() &&
        !late.BindQueries && !AccessRegistry::ResolveProvider(late.Session->Context()), "existing session upgraded after metadata completion");
    const ModuleGenerationOwner emptyOwner{{96, 1}, 1};
    auto empty = module; empty.Async.Grant.GrantedFeatures = 0;
    Require(worlds.InstallStaticModuleBinding(emptyOwner, empty, pin) &&
        worlds.AttachStaticControl({emptyOwner, {}, noFeature.Descriptor(9855), pin}), "no-feature attach");
    Require(!noFeature.BindQueries && !AccessRegistry::ResolveProvider(noFeature.Session->Context()), "missing feature produced Provider");
    failed.FailBind = true;
    Require(!worlds.AttachStaticControl({owner, {}, failed.Descriptor(9856), pin}) && failed.BindQueries == 1 &&
        failed.Destroys == 1 && !AccessRegistry::ResolveProvider(failed.Provider.Header.Context), "failed Bind leaked cached Provider");
}
void TestPlanOwnerBudget() {
    for (const unsigned mode : {0u, 1u, 2u}) {
        auto policy = BudgetLedgerConfig::Defaults();
        policy.PlanSourceRecords = mode == 0 ? 1 : 2;
        policy.PlanGenerationRecords = 2;
        policy.PlanCandidateRecords = 2;
        auto created = BudgetLedger::Create(policy); Require(created.IsSuccess(), "Plan budget config");
        std::shared_ptr<BudgetLedger> ledger = std::move(created).Value();
        EventLog events;
        SessionFixture first(ledger.get()), next(ledger.get());
        first.EmitCommand = next.EmitCommand = true;
        if (mode == 1) next.PlanBudget = first.PlanBudget;
        {
            WorldManager worlds(events);
            Require(worlds.BindHostAccessRegistry(0x89123 + mode, ledger).IsSuccess(), "Plan budget Host");
            const auto descriptor = [](SessionFixture& fixture, TypeId type) {
                ModuleDescriptorSnapshot result; result.Controls.push_back(fixture.Descriptor(type));
                return result;
            };
            const ModuleGenerationOwner owner{{101, 1}, 1};
            auto install = worlds.PrepareStaticInstall(owner, {}, descriptor(first, 9891), std::make_shared<int>(1));
            if (mode == 0) {
                Require(!install && install.GetError().Code() == "module.plan_capacity" &&
                    first.Destroys == 1 && first.SnapshotReleases == 1 &&
                    first.PlanBudget->Bytes == 0, "Source refusal failed to release snapshot/object/budget");
                continue;
            }
            Require(install.IsSuccess(), "First source admission");
            auto original = worlds.BuildCandidatePlan(install.Value(), ledger.get());
            Require(original.IsSuccess(), "First candidate admission");
            Require(worlds.Commit(install.Value()).IsSuccess(), "First candidate publication");
            worlds.Retire(install.Value());
            const auto bytes = first.PlanBudget->Bytes;
            const ModuleGenerationOwner nextOwner = mode == 1 ? owner : ModuleGenerationOwner{{102, 1}, 1};
            {
                if (mode == 1) {
                    auto candidate = worlds.AttachStaticControl({nextOwner, {}, next.Descriptor(9892), std::make_shared<int>(1)});
                    Require(!candidate && candidate.GetError().Code() == "module.plan_capacity" && next.Destroys == 1 &&
                        first.PlanBudget->Bytes == bytes, "Generation aggregate refusal disturbed the old source");
                } else {
                    auto candidate = worlds.PrepareStaticInstall(nextOwner, {}, descriptor(next, 9892), std::make_shared<int>(1));
                    Require(candidate.IsSuccess(), "Independent generation source admission");
                    auto refused = worlds.BuildCandidatePlan(candidate.Value(), ledger.get());
                    Require(!refused && refused.GetError().Code() == "module.plan_candidate_capacity",
                        "Candidate aggregate omitted a projected source");
                }
            }
            Require(worlds.HasStaticModuleBinding(owner) && !first.Destroys,
                "Failed candidate changed the published source");
        }
        // Fixture sessions themselves retain Host registry evidence; Plan storage
        // must nevertheless follow the graph/object owner rather than the fixture.
        Require(first.PlanBudget->Bytes == 0 && next.PlanBudget->Bytes == 0,
            "Plan source owner did not return generation accounting");
    }
}

void TestActualCommandBindBridge() {
    auto created = BudgetLedger::Create(BudgetLedgerConfig::Defaults()); Require(created.IsSuccess(), "Bind bridge budget");
    std::shared_ptr<BudgetLedger> ledger = std::move(created).Value(); EventLog events;
    SessionFixture fixture(ledger.get());
    WorldManager worlds(events); Require(worlds.BindHostAccessRegistry(987, ledger).IsSuccess(), "Bind directory");
    fixture.ProbeProvider = fixture.RegisterStorage = fixture.ProbeCommandBind = true;
    ModuleDescriptorSnapshot module; module.Controls.push_back(fixture.Descriptor(9881));
    module.AsyncPresent = true;
    module.Async.PackageRevision = 1;
    module.Async.DeclarationHash = module.Async.ManifestFingerprint = module.Async.PlanInputFingerprint = 1;
    module.Async.Grant.GrantedFeatures = AsyncHostFeatureBit(AsyncHostFeature::AccessGrant);
    TestAttachHostSelection(module.Async.Grant);
    module.Async.Grant.MaxAdmittedTasks = module.Async.Grant.MaxExecutingTasks = module.Async.Grant.MaxNestedDepth = 1;
    module.Async.Grant.WorkBudgetBytes = module.Async.Grant.ResultBudgetBytes = 4096;
    const ModuleGenerationOwner owner{{100, 1}, 1};
    auto candidate = worlds.PrepareStaticInstall(owner, {}, module, std::make_shared<int>(1));
    Require(candidate.IsSuccess(), "actual Bind candidate");
    auto plan = worlds.BuildCandidatePlan(candidate.Value(), ledger.get());
    if (!plan) throw std::runtime_error(std::string("actual C Bind plan: " + std::string(plan.GetError().Code()) + ": " + std::string(plan.GetError().Message())));
    Require(fixture.CommandBinds == 1 && fixture.AccessGrant.Provider, "actual C Bind did not capture grant");
    TyeAccessRequestV1 request{}; request.StructSize = sizeof(request); request.Backing = fixture.Backing;
    request.LayoutRevision = 1; auto unchanged = fixture.AccessGrant; TyeAbiModuleError error{};
    Require(!fixture.AccessBind.Bind(fixture.AccessBind.Header.Context, &request, &unchanged, &error) &&
        std::memcmp(&unchanged, &fixture.AccessGrant, sizeof(unchanged)) == 0, "saved Bind table survived callback");
    // Direct World owner commit is only a Bind/session fixture; full Scheduler
    // transaction publication is tested separately, never inferred from here.
    Executor executor;
    for (const auto& unit : plan.Value()->Units()) {
        if (unit->Commands().HostAccessGrants().empty()) continue;
        auto compiled = executor.Compile(unit->Commands(), AmbiguousAccessPolicy::Reject);
        Require(compiled.IsSuccess(), "candidate Bind grant compile");
        const auto denied = executor.Execute(compiled.Value(), {});
        Require(denied.Failed && !fixture.CommandRuns, "unpublished Provider executed");
    }
    Require(worlds.Commit(candidate.Value()).IsSuccess(), "actual C Bind owner commit"); worlds.Retire(candidate.Value());
}
void TestLauncherProviderBind() {
    auto created = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(created.IsSuccess(), "Launcher Provider budget");
    std::shared_ptr<BudgetLedger> ledger = std::move(created).Value();
    EventLog events;
    SessionFixture active(ledger.get()), rejected(ledger.get()), replacement(ledger.get()), demand(ledger.get()), paired(ledger.get());
    SessionFixture missingRoot(ledger.get()), missingPair(ledger.get()), childOnly(ledger.get()), childPair(ledger.get());
    WorldManager worlds(events);
    Require(worlds.BindHostAccessRegistry(986, ledger).IsSuccess(), "Launcher Provider directory");
    auto module = [](SessionFixture& fixture, TypeId type, abi::LauncherActivation activation) {
        fixture.ProbeProvider = fixture.RegisterStorage = true; fixture.LauncherType = type;
        const auto object = fixture.Descriptor(type);
        ModuleDescriptorSnapshot descriptor;
        auto& capability = descriptor.Async;
        descriptor.AsyncPresent = true;
        capability.PackageRevision = 1;
        capability.DeclarationHash = capability.ManifestFingerprint = capability.PlanInputFingerprint = 1;
        capability.Grant.GrantedFeatures = AsyncHostFeatureBit(AsyncHostFeature::AccessGrant);
        TestAttachHostSelection(capability.Grant);
        capability.Grant.MaxAdmittedTasks = capability.Grant.MaxExecutingTasks = capability.Grant.MaxNestedDepth = 1;
        capability.Grant.WorkBudgetBytes = capability.Grant.ResultBudgetBytes = 4096;
        LauncherDescriptorSnapshot launcher;
        launcher.Launcher = type; launcher.Name = "ProviderLauncher"; launcher.Activation = activation;
        launcher.Size = object.Size; launcher.Alignment = object.Alignment; launcher.CAbiLifecycle = object.CAbiLifecycle;
        launcher.Plan = object.Plan; launcher.Plan.Kind = TYE_PLAN_OBJECT_LAUNCHER;
        descriptor.Launchers.push_back(launcher);
        descriptor.HostPorts.push_back({type + 100, "ProviderPort", type, abi::ObjectScope::Static,
            abi::HostPortMultiplicity::Multiple, 1, 1, 1, 1});
        return descriptor;
    };
    auto publish = [&](WorldChangeCandidate& candidate) {
        auto plan = worlds.BuildCandidatePlan(candidate, ledger.get());
        if (!plan) throw std::runtime_error("Provider Launcher plan: " + std::string(plan.GetError().Code()));
        Require(worlds.Commit(candidate).IsSuccess(), "Provider Launcher commit"); worlds.Retire(candidate);
    };
    const ModuleGenerationOwner owner{{97, 1}, 1}; auto pin = std::make_shared<int>(1);
    auto descriptor = module(active, 9861, abi::LauncherActivation::AlwaysActive);
    auto installed = worlds.PrepareStaticInstall(owner, {}, descriptor, pin);
    Require(installed && active.Calls == "CBGR" && active.BindQueries == 1 &&
        !active.ConstructQueries && !active.RestoreQueries, "Launcher actual Bind order/window");
    publish(installed.Value());
    Require(active.Session->AdmissionOpen(), "Launcher not published");
    auto world = worlds.CreateWorld("Provider.Launcher", ValidationMode::Safe, WorldModuleMode::Manual);
    Require(world.IsSuccess(), "Launcher World");
    auto reused = worlds.PrepareInstall(world.Value(), owner, {}, descriptor, pin);
    Require(reused && active.BindCalls == 1, "shared Launcher rebound"); publish(reused.Value());
    rejected.FailBind = true;
    auto failedDescriptor = module(rejected, 9862, abi::LauncherActivation::AlwaysActive);
    auto failed = worlds.PrepareStaticInstall({{98, 1}, 1}, {}, failedDescriptor, pin);
    Require(!failed && rejected.Calls == "CBD" && rejected.BindQueries == 1 && rejected.Destroys == 1 &&
        rejected.StorageDrops == 1 && !AccessRegistry::ResolveProvider(rejected.Provider.Header.Context),
        "Launcher Bind failure did not retire storage/session exactly once");
    Require(active.Session->AdmissionOpen() && !active.Destroys && !active.StorageDrops &&
        worlds.DiagnosticSnapshot().LauncherInstanceCount == 1, "failed candidate changed published Launcher");
    replacement.FailBind = true;
    auto replacementDescriptor = module(replacement, 9861, abi::LauncherActivation::AlwaysActive);
    auto quiesce = worlds.PrepareInstanceQuiescence(owner);
    Require(quiesce.IsSuccess(), "Launcher replacement Prepare");
    auto state = worlds.CaptureQuiescedOwnedStateAtEpochBoundary(quiesce.Value());
    Require(state.IsSuccess(), "Launcher replacement Capture");
    auto failedReplacement = worlds.PrepareReplacement(owner, {owner.Module, 2}, {}, replacementDescriptor,
        state.Value(), std::move(quiesce).Value(), pin);
    Require(!failedReplacement && replacement.Calls == "CBD" && replacement.StorageDrops == 1 &&
        !AccessRegistry::ResolveProvider(replacement.Provider.Header.Context) &&
        active.Session->AdmissionOpen() && !active.Destroys && !active.StorageDrops &&
        worlds.HasStaticModuleBinding(owner) && worlds.HasModuleBinding(world.Value(), owner),
        "failed Launcher replacement did not restore the old generation");

    const ModuleGenerationOwner demandOwner{{99, 1}, 1};
    auto lazy = module(demand, 9871, abi::LauncherActivation::OnDemand);
    paired.RequiredPort = paired.ExportPort = demand.ExportPort = 9971;
    auto control = paired.Descriptor(9872); control.Scope = abi::ObjectScope::World;
    lazy.Controls.push_back(control); lazy.Launchers[0].Control = control.Type;
    lazy.Launchers[0].RequiredPort = 9971;
    lazy.Launchers[0].BindingContractVersion = 1; lazy.Launchers[0].BindingContractHash = 1;
    lazy.RequiredHostPorts.push_back({9971, "DemandPort", control.Type, abi::ObjectScope::Static,
        abi::LauncherBindingPolicy::Required, 1, 1, 1, 1});
    auto dormant = worlds.PrepareStaticInstall(demandOwner, {}, lazy, pin);
    Require(dormant && demand.Calls.empty(), "OnDemand bound before creation"); publish(dormant.Value());
    auto triggered = worlds.PrepareInstall(world.Value(), demandOwner, {}, lazy, pin);
    if (!triggered) throw std::runtime_error("OnDemand Provider install: " + std::string(triggered.GetError().Code()));
    Require(demand.Calls == "CBGR" && demand.BindQueries == 1 && !demand.ConstructQueries && !demand.RestoreQueries,
        "OnDemand Bind order/window");
    publish(triggered.Value());
    Require(worlds.DiagnosticSnapshot().LauncherBindings.size() == 1 && demand.BindCalls == 1,
        "OnDemand actual pairing missing");
    auto secondWorld = worlds.CreateWorld("Provider.Second", ValidationMode::Safe, WorldModuleMode::Manual);
    Require(secondWorld.IsSuccess(), "second pairing World");
    auto secondPair = worlds.PrepareInstall(secondWorld.Value(), demandOwner, {}, lazy, pin);
    Require(secondPair.IsSuccess(), "second OnDemand pairing"); publish(secondPair.Value());
    Require(demand.BindCalls == 1 && worlds.DiagnosticSnapshot().LauncherBindings.size() == 2,
        "OnDemand reused instance rebound");
    // A declared object Host Port addresses its source root. A missing root
    // export must not be rescued by any child/global Port match.
    for (unsigned variant = 0; variant < 2; ++variant) {
        auto& provider = variant ? childOnly : missingRoot;
        auto& consumer = variant ? childPair : missingPair;
        const TypeId type = 9901 + variant * 10;
        const TypeId port = type + 100;
        const ModuleGenerationOwner badOwner{{101 + variant, 1}, 1};
        auto bad = module(provider, type, abi::LauncherActivation::OnDemand);
        provider.ExportPort = variant ? port : 0;
        provider.ExportFromChild = variant != 0;
        consumer.RequiredPort = consumer.ExportPort = port;
        auto badControl = consumer.Descriptor(type + 1); badControl.Scope = abi::ObjectScope::World;
        bad.Controls.push_back(badControl); bad.Launchers[0].Control = badControl.Type;
        bad.Launchers[0].RequiredPort = port;
        bad.Launchers[0].BindingContractVersion = 1; bad.Launchers[0].BindingContractHash = 1;
        bad.RequiredHostPorts.push_back({port, "MissingRoot", badControl.Type, abi::ObjectScope::Static,
            abi::LauncherBindingPolicy::Required, 1, 1, 1, 1});
        auto dormantBad = worlds.PrepareStaticInstall(badOwner, {}, bad, pin);
        Require(bool(dormantBad), "Invalid-root dormant installation"); publish(dormantBad.Value());
        {
            auto candidate = worlds.PrepareInstall(world.Value(), badOwner, {}, bad, pin);
            Require(bool(candidate), "Invalid-root source acquisition");
            auto plan = worlds.BuildCandidatePlan(candidate.Value(), ledger.get());
            Require(!plan && plan.GetError().Code() == "host_port.provider_export_missing",
                "Host Port accepted a missing/wrong source root export");
        }
        Require(worlds.DiagnosticSnapshot().LauncherBindings.size() == 2 && active.Session->AdmissionOpen(),
            "Invalid-root candidate changed published owners");
    }
}
void TestSystemAndLauncherSessions() {
    auto created = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(created.IsSuccess(), "session budget failed");
    std::shared_ptr<BudgetLedger> ledger = std::move(created.Value());
    EventLog events;
    SessionFixture statics(ledger.get()), local(ledger.get()), failedConstruct(ledger.get()), failedBind(ledger.get()), launcher(ledger.get()), cancelled(ledger.get());
    WorldManager worlds(events);
    Require(worlds.BindHostAccessRegistry(892, ledger).IsSuccess(), "session directory failed");
    const ModuleGenerationOwner owner{{11, 1}, 1};
    auto system = [](SessionFixture& fixture, TypeId type) {
        const auto object = fixture.Descriptor(type);
        SystemDescriptorSnapshot descriptor;
        descriptor.Type = type; descriptor.Name = object.Name;
        descriptor.Size = object.Size; descriptor.Alignment = object.Alignment;
        descriptor.CAbiLifecycle = object.CAbiLifecycle;
        descriptor.Plan = object.Plan; descriptor.Plan.Kind = TYE_PLAN_OBJECT_SYSTEM;
        return descriptor;
    };
    Require(worlds.AttachStaticSystem({owner, {}, system(statics, 8921), std::make_shared<int>(1)}).IsSuccess(),
            "static System attach failed");
    auto world = worlds.CreateWorld("Session.World", ValidationMode::Safe, WorldModuleMode::Manual);
    Require(world.IsSuccess(), "session World failed");
    Require(worlds.AttachLocalSystem(world.Value(), {owner, {}, system(local, 8922), std::make_shared<int>(1)}).IsSuccess(),
            "World System attach failed");
    Require(statics.Session->AdmissionOpen() && local.Session->AdmissionOpen() &&
            statics.Session->Scope() == MakeStaticAsyncScopeIdentity(owner) &&
            local.Session->Scope() == AsyncScopeIdentity::World(world.Value()) &&
            statics.Session->Instance() != local.Session->Instance(), "System session identities collapsed");
    auto prepared = worlds.PrepareInstanceQuiescence(owner);
    Require(prepared && !statics.Session->AdmissionOpen() && !local.Session->AdmissionOpen(), "System Prepare left admission open");
    Require(worlds.AbortInstanceQuiescence(prepared.Value()) && statics.Session->AdmissionOpen() &&
            local.Session->AdmissionOpen(), "System Abort did not restore admission");
    failedConstruct.FailConstruct = true;
    Require(!worlds.AttachStaticSystem({owner, {}, system(failedConstruct, 8923), std::make_shared<int>(1)}),
            "failed System construction published");
    Require(failedConstruct.Session && !failedConstruct.Session->AdmissionOpen() && failedConstruct.Destroys == 0,
            "failed construction retained admission or destroyed unconstructed object");
    failedConstruct.Session->Publish();
    Require(!failedConstruct.Session->AdmissionOpen(), "construction failure did not retire session");
    failedBind.FailBind = true;
    Require(!worlds.AttachStaticSystem({owner, {}, system(failedBind, 8924), std::make_shared<int>(1)}),
            "failed System Bind published");
    Require(failedBind.Session && failedBind.Destroys == 1, "Bind failure did not destroy object exactly once");
    failedBind.Session->Publish();
    Require(!failedBind.Session->AdmissionOpen(), "Bind failure did not retire session");

    auto module = [](SessionFixture& fixture, TypeId type) {
        fixture.LauncherType = type;
        const auto object = fixture.Descriptor(type);
        ModuleDescriptorSnapshot descriptor;
        LauncherDescriptorSnapshot launcher;
        launcher.Launcher = type; launcher.Name = "SessionLauncher";
        launcher.Activation = abi::LauncherActivation::AlwaysActive;
        launcher.Size = object.Size; launcher.Alignment = object.Alignment;
        launcher.CAbiLifecycle = object.CAbiLifecycle;
        launcher.Plan = object.Plan; launcher.Plan.Kind = TYE_PLAN_OBJECT_LAUNCHER;
        descriptor.Launchers.push_back(launcher);
        descriptor.HostPorts.push_back({type + 100, "SessionPort", type, abi::ObjectScope::Static,
            abi::HostPortMultiplicity::Multiple, 1, 1, 1, 1});
        return descriptor;
    };
    const ModuleGenerationOwner launcherOwner{{12, 1}, 1};
    auto candidate = worlds.PrepareStaticInstall(launcherOwner, {}, module(launcher, 8931), std::make_shared<int>(1));
    Require(candidate && launcher.Session && !launcher.Session->AdmissionOpen() &&
            launcher.Session->Scope() == MakeStaticAsyncScopeIdentity(launcherOwner), "Launcher session missing or published early");
    auto launcherPlan = worlds.BuildCandidatePlan(candidate.Value(), ledger.get());
    if (!launcherPlan) throw std::runtime_error(std::string("Launcher plan: " + std::string(launcherPlan.GetError().Code()) + ": " + std::string(launcherPlan.GetError().Message())));
    auto launcherCommit = worlds.Commit(candidate.Value());
    if (!launcherCommit) throw std::runtime_error(std::string("Launcher commit: " + std::string(launcherCommit.GetError().Code()) + ": " + std::string(launcherCommit.GetError().Message())));
    Require(launcher.Session->AdmissionOpen(), "Launcher candidate failed to publish");
    auto quiesce = worlds.PrepareInstanceQuiescence(launcherOwner);
    Require(quiesce && !launcher.Session->AdmissionOpen(), "Launcher Prepare left admission open");
    Require(worlds.AbortInstanceQuiescence(quiesce.Value()) && launcher.Session->AdmissionOpen(), "Launcher Abort failed");
    auto commit = worlds.PrepareInstanceQuiescence(launcherOwner);
    Require(commit && worlds.CommitInstanceQuiescence(commit.Value()) && !launcher.Session->AdmissionOpen(), "Launcher Commit left admission open");
    auto rollback = worlds.PrepareStaticInstall({{13, 1}, 1}, {}, module(cancelled, 8932), std::make_shared<int>(1));
    Require(rollback && cancelled.Session, "rollback Launcher missing session");
    worlds.Cancel(rollback.Value());
    cancelled.Session->Publish();
    Require(!cancelled.Session->AdmissionOpen() && cancelled.Destroys == 1, "Launcher rollback failed to retire session exactly once");
}
void TestObjectSessionTransactions() {
    auto created = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(created.IsSuccess(), "budget creation failed");
    std::shared_ptr<BudgetLedger> ledger = std::move(created.Value());
    EventLog events;
    SessionFixture fixture(ledger.get()), second(ledger.get()), staged(ledger.get()), published(ledger.get());
    WorldManager worlds(events);
    Require(worlds.BindHostAccessRegistry(891, ledger).IsSuccess(), "session Host bind failed");
    const ModuleGenerationOwner owner{{8, 1}, 1};
    auto descriptor = fixture.Descriptor(8911);
    auto attached = worlds.AttachStaticControl({owner, {}, descriptor, std::make_shared<int>(1)});
    if (!attached) throw std::runtime_error(std::string("session object attach failed: " + std::string(attached.GetError().Code()) + ": " + std::string(attached.GetError().Message())));
    Require(fixture.Session && fixture.Session->AdmissionOpen() && fixture.Session->Owner() == owner,
            "actual Object Host did not publish exact session");
    auto storage = std::make_shared<std::array<std::uint64_t, 4>>();
    std::array<AccessRange, 1> ranges{{{0, sizeof(*storage)}}};
    struct Policy {
        WorldManager* Worlds;
        ModuleGenerationOwner Owner;
        std::shared_ptr<std::array<std::uint64_t, 4>> Storage;
        bool Pause = false;
        std::optional<WorldQuiesceTransaction> Transaction;
        BudgetLedger* Ledger = nullptr;
        std::uint64_t PreparedBytes = 0;
    };
    auto policy = std::make_shared<Policy>(Policy{&worlds, owner, storage});
    NativeAccessBacking d{owner, fixture.Session->Scope(), storage->data(), sizeof(*storage), 8, 1, ranges,
        std::make_shared<int>(2), policy,
        [](const void* p, const AccessConsumer&, std::uint32_t) -> std::uint32_t {
            auto& policy = *const_cast<Policy*>(static_cast<const Policy*>(p));
            if (policy.Pause) {
                auto transaction = policy.Worlds->PrepareInstanceQuiescence(policy.Owner);
                if (!transaction) return 0;
                policy.Transaction.emplace(std::move(transaction).Value());
                policy.PreparedBytes = policy.Ledger->Snapshot().Global.ChargedBytes;
            }
            return 1;
        }, fixture.Session};
    auto root = worlds.Accesses()->RegisterNative(d);
    Require(root.IsSuccess(), "session root rejected");
    AccessConsumer consumer{owner, d.Scope, {1, 0, 1}, AccessMode::Read};
    auto grant = worlds.Accesses()->Bind(root.Value(), 1, 0, consumer, false);
    Require(grant.IsSuccess(), "session grant rejected");
    const auto beforeAuthorization = ledger->Snapshot().Global.ChargedBytes;
    policy->Ledger = ledger.get();
    policy->Pause = true;
    ErrorIs(worlds.Accesses()->Bind(root.Value(), 1, 0, consumer, false), "access.session_closed");
    Require(policy->Transaction && policy->PreparedBytes > beforeAuthorization &&
                ledger->Snapshot().Global.ChargedBytes == policy->PreparedBytes,
            "closing during Authorize minted a grant or retained its budget");
    ledger->CloseOrdinaryAdmission();
    Require(worlds.AbortInstanceQuiescence(*policy->Transaction).IsSuccess(), "reentrant Prepare did not Abort");
    policy->Transaction.reset(); policy->Pause = false;
    Require(ledger->Snapshot().Global.ChargedBytes == beforeAuthorization,
            "Aborted Quiesce retained target or transaction storage budget");
    auto deniedTargets = worlds.PrepareInstanceQuiescence(owner);
    Require(!deniedTargets && fixture.Session->AdmissionOpen() &&
                ledger->Snapshot().Global.ChargedBytes == beforeAuthorization,
            "Target budget rejection changed admission or retained a transaction");
    {
        auto stopping = worlds.PrepareInstanceQuiescence(owner, abi::ObjectQuiesceReason::Stop);
        Require(stopping && worlds.AbortInstanceQuiescence(stopping.Value()),
                "Stop target storage incorrectly depended on ordinary admission");
    }
    Require(ledger->Snapshot().Global.ChargedBytes == beforeAuthorization,
            "Stop target budget was not returned");
    ledger->OpenOrdinaryAdmission();
    second.FailPrepare = true;
    Require(worlds.AttachStaticControl({owner, {}, second.Descriptor(8913), std::make_shared<int>(1)}).IsSuccess(),
            "second object attach failed");
    Require(second.Session->Instance() != fixture.Session->Instance(), "same owner/scope objects shared a session identity");
    auto failedPrepare = worlds.PrepareInstanceQuiescence(owner);
    if (failedPrepare || !fixture.Session->AdmissionOpen() || !second.Session->AdmissionOpen())
        std::cerr << "prepare rollback diagnostic: success=" << bool(failedPrepare)
                  << " code=" << (failedPrepare ? std::string_view{} : failedPrepare.GetError().Code())
                  << " first_open=" << fixture.Session->AdmissionOpen()
                  << " second_open=" << second.Session->AdmissionOpen() << '\n';
    Require(!failedPrepare && fixture.Session->AdmissionOpen() && second.Session->AdmissionOpen(),
            "participant failure failed to restore session admission");
    second.FailPrepare = false;
    auto prepared = worlds.PrepareInstanceQuiescence(owner);
    Require(prepared && !grant.Value()->AdmissionOpen(), "Prepare left new admission open");
    ErrorIs(worlds.Accesses()->Bind(root.Value(), 1, 0, consumer, false), "access.session_closed");
    Require(worlds.AbortInstanceQuiescence(prepared.Value()) && grant.Value()->AdmissionOpen(), "Abort failed to restore admission");
    Require(worlds.Accesses()->Revoke(owner, root.Value()).IsSuccess(), "explicit revoke failed");
    auto again = worlds.PrepareInstanceQuiescence(owner);
    Require(again && worlds.AbortInstanceQuiescence(again.Value()) && !grant.Value()->AdmissionOpen(), "Abort revived explicit revoke");
    fixture.FailAbort = true;
    auto failingAbort = worlds.PrepareInstanceQuiescence(owner);
    Require(failingAbort.IsSuccess(), "Prepare for failing Abort failed");
    ErrorIs(worlds.AbortInstanceQuiescence(failingAbort.Value()), "world.quiescence_abort_resident_retiring");
    Require(!fixture.Session->AdmissionOpen() && failingAbort.Value().Phase() == WorldQuiescePhase::ResidentRetiring,
            "silent Abort failure reopened session");
    fixture.CommitFailures = 1;
    auto blocked = worlds.CommitInstanceQuiescence(failingAbort.Value());
    Require(blocked && blocked.Value().HasBlockers(), "Commit blocker lost");
    auto retried = worlds.CommitInstanceQuiescence(failingAbort.Value());
    Require(retried && !retried.Value().HasBlockers() && fixture.Commits == 2 && fixture.Destroys == 0,
            "Commit retry duplicated owner cleanup");
    Require(!fixture.Session->AdmissionOpen(), "Commit reopened session");
    // Candidate-owned bridge is closed on rollback, without changing the live object session.
    ModuleDescriptorSnapshot module;
    module.Controls.push_back(staged.Descriptor(8912));
    const ModuleGenerationOwner next{{9, 1}, 1};
    auto candidate = worlds.PrepareStaticInstall(next, {}, module, std::make_shared<int>(3));
    Require(candidate && staged.Session && !staged.Session->AdmissionOpen(), "candidate session was absent or published early");
    Require(staged.Session->Instance() != fixture.Session->Instance(), "object session identity reused");
    auto stagedStorage = std::make_shared<std::array<std::uint64_t, 4>>();
    auto stagedDescriptor = d;
    stagedDescriptor.Owner = next; stagedDescriptor.Scope = staged.Session->Scope();
    stagedDescriptor.Session = staged.Session;
    stagedDescriptor.Base = stagedStorage->data(); stagedDescriptor.StorageOwner = stagedStorage;
    stagedDescriptor.Authorize = [](const void*, const AccessConsumer&, std::uint32_t) -> std::uint32_t { return 1; };
    auto stagedRoot = worlds.Accesses()->RegisterNative(stagedDescriptor);
    Require(stagedRoot.IsSuccess(), "candidate backing registration failed");
    struct Observation {
        std::weak_ptr<const void> Storage, Code;
        std::weak_ptr<AccessProviderSession> Session;
        bool AliveAfterCancel = false;
    } observed;
    struct CancelPolicy {
        WorldManager* Worlds;
        WorldChangeCandidate* Candidate;
        ModuleGenerationOwner Owner;
        AccessBackingHandle Root;
        std::shared_ptr<std::array<std::uint64_t, 4>> Storage;
        Observation* Observed;
    };
    Require(worlds.Accesses()->Release(next, stagedRoot.Value()).IsSuccess(), "staged root reset failed");
    auto cancelPolicy = std::make_shared<CancelPolicy>(CancelPolicy{&worlds, &candidate.Value(), next, {}, stagedStorage, &observed});
    stagedDescriptor.StorageOwner = cancelPolicy;
    stagedDescriptor.CodeLifetime = std::make_shared<int>(33);
    stagedDescriptor.Authorize = [](const void* p, const AccessConsumer&, std::uint32_t) -> std::uint32_t {
        auto& policy = *static_cast<const CancelPolicy*>(p);
        policy.Worlds->Cancel(*policy.Candidate);
        const auto released = policy.Worlds->Accesses()->Release(policy.Owner, policy.Root);
        policy.Observed->AliveAfterCancel = !released && released.GetError().Code() == "access.backing_unavailable" &&
            !policy.Observed->Storage.expired() &&
            !policy.Observed->Code.expired() && !policy.Observed->Session.expired();
        return 1;
    };
    auto duringCancel = worlds.Accesses()->RegisterNative(stagedDescriptor);
    Require(duringCancel.IsSuccess(), "cancel-policy root registration failed");
    cancelPolicy->Root = duringCancel.Value();
    observed.Storage = stagedStorage; observed.Code = stagedDescriptor.CodeLifetime; observed.Session = staged.Session;
    const auto stagedScope = staged.Session->Scope();
    stagedDescriptor = {}; stagedStorage.reset(); cancelPolicy.reset(); staged.Session.reset();
    // The in-flight Bind's Root is now the independent owner while Cancel removes
    // the Object and Host retirement removes the view. A second Release must
    // reject, while in-flight policy still retains storage/session/code.
    ErrorIs(worlds.Accesses()->Bind(duringCancel.Value(), 1, 0,
        {next, stagedScope, {1, 0, 1}, AccessMode::Read}, false), "access.session_closed");
    Require(staged.Destroys == 1 && observed.AliveAfterCancel && observed.Storage.expired() && observed.Code.expired() && observed.Session.expired(),
            "Authorize cancellation lost independent storage/session or cleaned object twice");
    ModuleDescriptorSnapshot publishedModule;
    publishedModule.Controls.push_back(published.Descriptor(8914));
    auto success = worlds.PrepareStaticInstall({{10, 1}, 1}, {}, publishedModule, std::make_shared<int>(4));
    Require(success && published.Session && !published.Session->AdmissionOpen(), "staged session published early");
    auto plan = worlds.BuildCandidatePlan(success.Value(), ledger.get());
    Require(plan && worlds.Commit(success.Value()) && published.Session->AdmissionOpen(), "candidate commit did not publish session");
}

struct GrantCommand {
    AccessRegistry* Registry;
    AccessBackingHandle Backing;
    AsyncScopeIdentity Scope;
    std::size_t* Binds;
    std::size_t* Runs;
    bool Promote = false;
    AccessMode Mode = AccessMode::Read;
    std::uint32_t Partition = 0;
    Result<void> Bind(CommandBindContext& context) {
        ++*Binds;
        auto grant = Registry->BindNativeCommand(context, Scope, Backing, 1, Partition, Mode);
        if (!grant) return Result<void>::Failure(grant.GetError());
        if (Promote) {
            const auto key = grant.Value()->Footprint().back().Key;
            return context.DeclareAccess(key, CommandAccessMode::Write);
        }
        return Result<void>::Success();
    }
    CommandResult Run(CommandRunContext&) { ++*Runs; return CommandResult::Success(); }
};

struct GrantStorageCommand {
    AccessRegistry* Registry;
    AccessBackingHandle Backing;
    AsyncScopeIdentity Scope;
    std::ptrdiff_t RejectAfter = -1;
    Result<void> Bind(CommandBindContext& context) {
        AccessRejectAfter = RejectAfter;
        for (std::uint32_t partition = 0; partition != 2; ++partition) {
            auto bound = Registry->BindNativeCommand(context, Scope, Backing, 1, partition, AccessMode::Read);
            if (!bound) {
                AccessRejectAfter = -1;
                return Result<void>::Failure(bound.GetError());
            }
        }
        AccessRejectAfter = -1;
        return Result<void>::Success();
    }
    CommandResult Run(CommandRunContext&) { return CommandResult::Success(); }
};
Result<CommandPackage<SchedulerCommand>> MakeGrantStoragePackage(WorldManager& worlds,
    ModuleGenerationOwner owner, AccessBackingHandle backing, std::ptrdiff_t rejectAfter = -1) {
    SchedulerSystemHost host("Storage.Grants", owner);
    Require(bool(host.Connect(worlds.GetStaticSystemHost())), "Grant storage original Host connection");
    auto update = host.BeginUpdate();
    Require(update.Bind<GrantStorageCommand>({.Name = "Storage.Read"},
        GrantStorageCommand{worlds.Accesses(), backing, MakeStaticAsyncScopeIdentity(owner), rejectAfter}) &&
        update.Commit(), "Grant storage original Command definition");
    HostBuildContext context;
    const std::array providers{owner};
    Require(bool(context.SetCapabilityProviderScope(providers)), "Grant storage original closure");
    return worlds.GetStaticSystemHost().BuildPlanChild(host, context);
}
void TestAccessGrantStorageBudget() {
    unsigned observations = 0, early = 0, weakDelays = 0, codeAtFree = 0, failures = 0;
    const ModuleGenerationOwner owner{{86, 1}, 1};
    for (unsigned kind = 0; kind != 3; ++kind) for (bool weak : {false, true}) {
        auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults()); Require(bool(made), "Grant storage ledger");
        std::shared_ptr<BudgetLedger> ledger = std::move(made).Value();
        EventLog events;
        auto worlds = std::make_unique<WorldManager>(events);
        Require(worlds->BindHostAccessRegistry(9931, ledger) && worlds->InstallStaticModuleBinding(owner),
            "Grant storage original World directory/owner");
        auto data = std::make_shared<std::array<std::uint64_t, 8>>();
        auto code = std::make_shared<int>(21);
        const std::array<AccessRange, 2> ranges{{{0,32}, {32,64}}};
        auto registered = worlds->Accesses()->RegisterNative({owner, MakeStaticAsyncScopeIdentity(owner),
            data->data(), 64, 8, 1, ranges, code, data,
            [](const void*, const AccessConsumer&, std::uint32_t) -> std::uint32_t { return 1; }});
        Require(bool(registered), "Grant storage original backing");
        std::shared_ptr<const AccessRegistry::Grant> grant;
        std::shared_ptr<const HostCommandAccessGrantSet> set;
        AccessAllocations.fill({}); AccessTraceOverflow = false; TraceAccessStorage = true;
        if (!kind) {
            auto bound = worlds->Accesses()->Bind(registered.Value(), 1, 0,
                {owner, MakeStaticAsyncScopeIdentity(owner), {1,0,1}, AccessMode::Read}, false);
            Require(bool(bound), "Grant storage original Bind"); grant = std::move(bound).Value();
        } else {
            auto package = MakeGrantStoragePackage(*worlds, owner, registered.Value());
            Require(package && package.Value().HostAccessGrants().size() == 1, "Grant storage original captured set");
            set = package.Value().HostAccessGrants().front();
            Require(set->Entries().size() == 2, "Grant storage actual appended entries");
        }
        TraceAccessStorage = false; Require(!AccessTraceOverflow, "Grant storage trace capacity");
        auto storage = kind ? world_test::AccessStorageAccess::CaptureGrantSet(set, kind == 2) :
            world_test::AccessStorageAccess::CaptureGrant(grant);
        Require(storage.Storage && storage.Reservation && !storage.Owner.expired(), "Grant storage original identity");
        const auto address = reinterpret_cast<std::uintptr_t>(storage.Storage);
        const void* allocation = nullptr;
        for (const auto& entry : AccessAllocations) {
            const auto start = reinterpret_cast<std::uintptr_t>(entry.Address);
            if (entry.Address && address >= start && address-start < entry.Size) {
                Require(!allocation, "Grant storage overlapping allocation trace"); allocation = entry.Address;
            }
        }
        Require(allocation, "Grant storage actual allocation");
        Require(bool(worlds->Accesses()->Release(owner, registered.Value())), "Grant storage original backing release");
        worlds.reset(); data.reset(); AccessCodeAtFree = code; code.reset();
        Require(!AccessCodeAtFree.expired(), "Original grant/set must retain the Root code after World exit");
        if (!weak) storage.Owner.reset();
        WatchedAccessStorage = allocation; AccessStorageLedger = ledger.get(); AccessStorageBudgetId = storage.Reservation;
        AccessStorageFreed = false; AccessRefundAfterFree = false; AccessCodeLiveAtFree = false; AccessStorageRefunds = 0;
        budget_ledger_test::SetRetirementHook(&ObserveAccessRefund);
        grant.reset(); set.reset();
        budget_ledger_test::SetRetirementHook(nullptr);
        Require(AccessStorageRefunds == 1 && storage.Owner.expired(), "Grant storage exact reservation retirement");
        ++observations; early += !AccessRefundAfterFree; weakDelays += !AccessStorageFreed;
        storage.Owner.reset();
        Require(AccessStorageFreed && !WatchedAccessStorage, "Grant storage actual final free");
        codeAtFree += AccessCodeLiveAtFree;
        Require(AccessCodeAtFree.expired(), "Grant storage original code final release");
        AccessCodeAtFree.reset(); AccessStorageBudgetId = 0; AccessStorageLedger = nullptr;
        Require(!ledger->Snapshot().Global.ChargedBytes && !ledger->Snapshot().Global.ReservedBytes,
            "Grant storage exact final refund");
    }
    {
        auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults()); Require(bool(made), "Grant failure ledger");
        std::shared_ptr<BudgetLedger> ledger = std::move(made).Value();
        EventLog events;
        {
            WorldManager worlds(events);
            Require(worlds.BindHostAccessRegistry(9932, ledger) && worlds.InstallStaticModuleBinding(owner),
                "Grant failure original World directory/owner");
            auto data = std::make_shared<std::array<std::uint64_t, 8>>();
            const std::array<AccessRange, 2> ranges{{{0,32}, {32,64}}};
            auto registered = worlds.Accesses()->RegisterNative({owner, MakeStaticAsyncScopeIdentity(owner),
                data->data(), 64, 8, 1, ranges, std::make_shared<int>(22), data,
                [](const void*, const AccessConsumer&, std::uint32_t) -> std::uint32_t { return 1; }});
            Require(bool(registered), "Grant failure original backing");
            const auto before = ledger->Snapshot().Global;
            bool accepted = false;
            for (std::ptrdiff_t index = 0; index != 40 && !accepted; ++index) {
                {
                    auto package = MakeGrantStoragePackage(worlds, owner, registered.Value(), index);
                    AccessRejectAfter = -1;
                    if (!package) ++failures;
                    else { accepted = true; Require(package.Value().HostAccessGrants().front()->Entries().size() == 2,
                        "Grant failure recovery captured original two entries"); }
                }
                const auto after = ledger->Snapshot().Global;
                Require(after.ChargedBytes == before.ChargedBytes && after.ReservedBytes == before.ReservedBytes,
                    "Grant/capture allocation failure must preserve original directory fees");
            }
            Require(accepted && failures, "Grant/capture actual allocation failure and retry");
        }
        Require(!ledger->Snapshot().Global.ChargedBytes && !ledger->Snapshot().Global.ReservedBytes,
            "Grant failure exact final refund");
    }
    std::cout << "access_grant_storage observations=" << observations << " early_refunds=" << early
        << " weak_delays=" << weakDelays << " code_at_free=" << codeAtFree << "/6 failures=" << failures << '\n';
    Require(observations == 6 && !early && !weakDelays && codeAtFree == 6,
        "Grant/set storage refunded/delayed or lost original code before actual free");
}

void TestCompiledGrantSnapshots() {
    auto created = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(created.IsSuccess(), "plan budget failed");
    std::shared_ptr<BudgetLedger> ledger = std::move(created.Value());
    EventLog events;
    WorldManager worlds(events);
    Require(worlds.BindHostAccessRegistry(913, ledger).IsSuccess(), "plan directory failed");
    const ModuleGenerationOwner provider{{31, 1}, 1}, consumer{{32, 1}, 1};
    Require(worlds.InstallStaticModuleBinding(provider) && worlds.InstallStaticModuleBinding(consumer), "plan owners failed");
    auto storage = std::make_shared<std::array<std::uint64_t, 8>>();
    std::weak_ptr<const void> weakStorage = storage;
    const std::array<AccessRange, 2> ranges{{{0, 32}, {32, 64}}};
    NativeAccessBacking descriptor{provider, MakeStaticAsyncScopeIdentity(provider), storage->data(), 64, 8, 1,
        ranges, std::make_shared<int>(1), storage,
        [](const void*, const AccessConsumer&, std::uint32_t) -> std::uint32_t { return 1; }};
    auto backing = worlds.Accesses()->RegisterNative(descriptor);
    Require(backing.IsSuccess(), "plan backing failed");
    descriptor = {}; storage.reset();
    std::size_t binds = 0, runs = 0;
    auto host = std::make_unique<SchedulerSystemHost>("Grant.Static", consumer);
    Require(host->Connect(worlds.GetStaticSystemHost()).IsSuccess(), "plan static connect failed");
    {
        auto update = host->BeginUpdate();
        Require(update.Bind<GrantCommand>({.Name = "Grant.Read"}, GrantCommand{worlds.Accesses(), backing.Value(),
            MakeStaticAsyncScopeIdentity(consumer), &binds, &runs}) && update.Commit(), "plan command failed");
    }
    auto snapshot = worlds.BuildRuntimePlanSnapshot(1, ledger.get());
    if (!snapshot) throw std::runtime_error(std::string("grant snapshot: " + std::string(snapshot.GetError().Code()) + ": " + std::string(snapshot.GetError().Message())));
    const auto findGrantUnit = [](const auto& plan) -> std::shared_ptr<const RuntimePlanUnit> {
        for (const auto& unit : plan->Units()) if (!unit->Commands().HostAccessGrants().empty()) return unit;
        return {};
    };
    auto unit = findGrantUnit(snapshot.Value());
    Require(unit && binds == 1 && unit->Commands().HostAccessGrants().size() == 1 &&
        unit->Publication().AccessGrantsValid, "real Static grant snapshot was omitted");
    Require(std::any_of(unit->Publication().ModulePins.begin(), unit->Publication().ModulePins.end(),
        [&](const auto& pin) { return pin.Owner == provider && pin.SharedStatic; }), "authorized provider pin missing");
    auto cached = worlds.BuildRuntimePlanSnapshot(2, ledger.get());
    Require(cached && findGrantUnit(cached.Value()) == unit && binds == 1, "grant plan cache rebound or lost evidence");
    ModuleManager modules(events, nullptr, TestHostInterfaceSupport());
    Executor executor;
    Scheduler scheduler(executor, events);
    RuntimeChangeCoordinator changes(modules, worlds, scheduler);
    auto compiled = executor.Compile(unit->Commands(), AmbiguousAccessPolicy::Reject);
    Require(compiled.IsSuccess(), "real grant package did not compile");
    executor.Execute(compiled.Value(), {});
    executor.Execute(compiled.Value(), {});
    Require(runs == 2 && binds == 1, "compiled native Command unexpectedly rebound");

    CommandPackage<SchedulerCommand> malformed;
    malformed.SourceHost = unit->Commands().SourceHost;
    malformed.SourceRevision = unit->Commands().SourceRevision;
    malformed.Nodes = unit->Commands().Nodes;
    malformed.Accesses = unit->Commands().Accesses;
    ErrorIs(executor.Compile(malformed, AmbiguousAccessPolicy::Reject), "access.unproven_declaration");
    malformed = unit->Commands();
    malformed.Nodes.front().Command.Owner.CodeGeneration++;
    ErrorIs(executor.Compile(malformed, AmbiguousAccessPolicy::Reject), "access.command_owner_mismatch");
    malformed = unit->Commands();
    malformed.Accesses.back().Mode = CommandAccessMode::Write;
    ErrorIs(executor.Compile(malformed, AmbiguousAccessPolicy::Reject), "access.unproven_declaration");
    malformed = unit->Commands();
    malformed.Accesses.back().Command.Generation++;
    Require(!executor.Compile(malformed, AmbiguousAccessPolicy::Reject), "foreign Command evidence compiled");

    const auto world = worlds.CreateWorld("Grant.World", ValidationMode::Safe, WorldModuleMode::Manual);
    Require(world && worlds.InstallModuleBinding(world.Value(), consumer), "grant World setup failed");
    auto worldHost = std::make_unique<WorldCommandSystemHost>("Grant.World.Command", consumer);
    Require(worldHost->Connect(*worlds.GetWorldSystemHost(world.Value())).IsSuccess(), "grant World connect failed");
    {
        auto update = worldHost->BeginUpdate();
        Require(update.Bind<GrantCommand>({.Name = "Grant.World.Read"}, GrantCommand{worlds.Accesses(), backing.Value(),
            AsyncScopeIdentity::World(world.Value()), &binds, &runs}) && update.Commit(), "World grant command failed");
    }
    auto worldPlan = worlds.BuildWorldPlanUnit(world.Value());
    Require(worldPlan && worldPlan.Value()->Commands().HostAccessGrants().size() == 1 &&
        executor.Compile(worldPlan.Value()->Commands(), AmbiguousAccessPolicy::Reject), "World-uptranslated grant did not compile");
    auto wrongScope = worldPlan.Value()->Publication();
    wrongScope.AsyncScope = MakeStaticAsyncScopeIdentity(consumer);
    ErrorIs(RuntimePlanUnit::Create(worldPlan.Value()->Id(), worldPlan.Value()->Revision(), worldPlan.Value()->Fingerprint(),
        worldPlan.Value()->Version(), worlds.ScopeOf(world.Value()), worldPlan.Value()->Commands(),
        RuntimePlanValidationMode::Safe, wrongScope), "access.publication_grant_stale");
    EventLog foreignEvents;
    WorldManager foreign(foreignEvents);
    Require(foreign.BindHostAccessRegistry(915, ledger) && foreign.InstallStaticModuleBinding(provider), "foreign directory setup failed");
    auto foreignWorld = foreign.CreateWorld("Foreign.World", ValidationMode::Safe, WorldModuleMode::Manual);
    Require(foreignWorld && foreignWorld.Value() == world.Value() && foreign.InstallModuleBinding(foreignWorld.Value(), consumer), "foreign World setup failed");
    auto foreignPackage = worldPlan.Value()->Commands();
    foreignPackage.SourceRevision = foreign.PlanVersionOf(foreignWorld.Value()).TopologyRevision;
    ErrorIs(foreign.BuildWorldPlanUnit(foreignWorld.Value(), std::move(foreignPackage)), "access.publication_closure_invalid");
    auto missingProvider = unit->Publication();
    std::erase_if(missingProvider.ModulePins, [&](const auto& pin) { return pin.Owner == provider; });
    ErrorIs(RuntimePlanUnit::Create(unit->Id(), unit->Revision(), unit->Fingerprint(), unit->Version(), {},
        unit->Commands(), RuntimePlanValidationMode::Inherit, missingProvider), "access.provider_outside_closure");

    // The real compiler consumes canonical partition/structure footprints.
    const auto compilePair = [&](AccessMode secondMode, std::uint32_t secondPartition) {
        SchedulerSystemHost pair("Grant.Pair", consumer);
        Require(pair.Connect(worlds.GetStaticSystemHost()).IsSuccess(), "pair connect failed");
        auto update = pair.BeginUpdate();
        Require(update.Bind<GrantCommand>({.Name = "Grant.Pair.First"}, GrantCommand{worlds.Accesses(), backing.Value(),
            MakeStaticAsyncScopeIdentity(consumer), &binds, &runs, false, AccessMode::Write, 0}) &&
            update.Bind<GrantCommand>({.Name = "Grant.Pair.Second"}, GrantCommand{worlds.Accesses(), backing.Value(),
            MakeStaticAsyncScopeIdentity(consumer), &binds, &runs, false, secondMode, secondPartition}) && update.Commit(),
            "pair declarations failed");
        HostBuildContext context;
        const std::array providers{provider, consumer};
        Require(context.SetCapabilityProviderScope(providers).IsSuccess(), "pair closure failed");
        auto package = worlds.GetStaticSystemHost().BuildPlanChild(pair, context);
        Require(package.IsSuccess(), "pair translation failed");
        return executor.Compile(package.Value(), AmbiguousAccessPolicy::Reject);
    };
    Require(compilePair(AccessMode::Write, 1).IsSuccess(), "disjoint partitions were serialized by a global domain");
    Require(!compilePair(AccessMode::Write, 0), "two writes to the same canonical partition compiled unordered");
    Require(!compilePair(AccessMode::StructureWrite, 0), "structure write missed a partition conflict");
    const auto priorBinds = binds;

    Require(worlds.RemoveStaticModuleBinding(provider.Module), "provider removal failed");
    const ModuleGenerationOwner nextProvider{provider.Module, provider.CodeGeneration + 1};
    Require(worlds.InstallStaticModuleBinding(nextProvider).IsSuccess(), "next provider install failed");
    Require(!worlds.BuildRuntimePlanSnapshot(3, ledger.get()) && binds == priorBinds,
        "new provider generation reused the old grant authorization");
    Require(worlds.RemoveStaticModuleBinding(provider.Module) && worlds.InstallStaticModuleBinding(provider), "provider restore failed");
    Require(worlds.BuildRuntimePlanSnapshot(4, ledger.get()).IsSuccess(), "restoring original provider did not restore valid immutable Bind evidence");

    // A cached Bind cannot authorize a candidate after the provider is revoked.
    Require(worlds.Accesses()->Revoke(provider, backing.Value()).IsSuccess(), "plan revoke failed");
    auto rejected = worlds.BuildRuntimePlanSnapshot(5, ledger.get());
    Require(!rejected && binds == priorBinds, "cached grants bypassed publication preparation validation");
    Require(worlds.Accesses()->Release(provider, backing.Value()).IsSuccess(), "plan source release failed");
    Require(!weakStorage.expired(), "failed candidate released the old compiled plan owner");
    // No Run after Revoke here: runtime InvocationAuthority is still closed.
}

enum class GrantPublicationCase {
    RevokeBefore, PrepareBefore, RetireBefore, GenerationBefore, Success,
    RevokeInsideClaim, RevokeAfterClaim, OwnerFailure, Cancel, MissingGate, ForeignGate
};
void TestGrantPublicationRejection(GrantPublicationCase scenario = GrantPublicationCase::RevokeBefore) {
    auto created = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(created.IsSuccess(), "publication budget failed");
    std::shared_ptr<BudgetLedger> ledger = std::move(created.Value());
    EventLog events;
    WorldManager worlds(events);
    ModuleManager modules(events, nullptr, TestHostInterfaceSupport());
    Executor executor;
    Scheduler scheduler(executor, events);
    Require(worlds.BindHostAccessRegistry(916, ledger).IsSuccess(), "publication directory failed");
    const ModuleGenerationOwner provider{{41, 1}, 1}, consumer{{42, 1}, 1};
    Require(worlds.InstallStaticModuleBinding(provider) && worlds.InstallStaticModuleBinding(consumer),
        "publication owners failed");
    auto storage = std::make_shared<std::array<std::uint64_t, 4>>();
    const std::array<AccessRange, 1> ranges{{{0, 32}}};
    NativeAccessBacking descriptor{provider, MakeStaticAsyncScopeIdentity(provider), storage->data(), 32, 8, 1,
        ranges, std::make_shared<int>(1), storage,
        [](const void*, const AccessConsumer&, std::uint32_t) -> std::uint32_t { return 1; }};
    // Create the session before RuntimeControl binds the original gate, so the
    // test also covers setup order rather than only subsequently created sessions.
    std::shared_ptr<AccessProviderSession> session;
    if (scenario == GrantPublicationCase::PrepareBefore || scenario == GrantPublicationCase::RetireBefore) {
        auto prepared = worlds.Accesses()->CreateProviderSession(provider, descriptor.Scope);
        Require(prepared.IsSuccess(), "publication session failed");
        session = std::move(prepared).Value(); session->Publish(); descriptor.Session = session;
    }
    Executor foreignExecutor;
    Scheduler foreignScheduler(foreignExecutor, events);
    std::unique_ptr<RuntimeChangeCoordinator> changes;
    if (scenario != GrantPublicationCase::MissingGate)
        changes = std::make_unique<RuntimeChangeCoordinator>(modules, worlds,
            scenario == GrantPublicationCase::ForeignGate ? foreignScheduler : scheduler);
    // Attempting a second gate cannot silently move existing directory/sessions.
    std::unique_ptr<RuntimeChangeCoordinator> rebind;
    if (scenario == GrantPublicationCase::ForeignGate)
        rebind = std::make_unique<RuntimeChangeCoordinator>(modules, worlds, scheduler);
    if (rebind) ErrorIs(rebind->RequestUnload(provider.Module), "runtime.publication_gate_mismatch");
    auto backing = worlds.Accesses()->RegisterNative(descriptor);
    Require(backing.IsSuccess(), "publication backing failed");
    std::size_t binds = 0, runs = 0;
    SchedulerSystemHost host("Grant.Publication", consumer);
    Require(host.Connect(worlds.GetStaticSystemHost()).IsSuccess(), "publication connect failed");
    auto update = host.BeginUpdate();
    Require(update.Bind<GrantCommand>({.Name = "Grant.Publication.Read"}, GrantCommand{worlds.Accesses(),
        backing.Value(), MakeStaticAsyncScopeIdentity(consumer), &binds, &runs}) && update.Commit(),
        "publication command failed");
    auto snapshot = worlds.BuildRuntimePlanSnapshot(1, ledger.get());
    Require(snapshot.IsSuccess(), "publication snapshot failed");
    std::shared_ptr<const HostCommandAccessGrantSet> retainedSet;
    for (const auto& unit : snapshot.Value()->Units())
        if (!unit->Commands().HostAccessGrants().empty()) retainedSet = unit->Commands().HostAccessGrants().front();
    Require(retainedSet != nullptr, "publication lost its original Grant set");
    const auto originalOwners = retainedSet.use_count();
    int boundary = 0;
    Require(scheduler.SetEpochBoundaryHandler({&boundary, [](void*) noexcept {}, [](void*) noexcept {}, {},
        [](void*) noexcept { return true; }}).IsSuccess(), "publication boundary failed");
    auto ticket = scheduler.SubmitPlan(snapshot.Value());
    Require(ticket.IsSuccess(), "publication submit failed");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (scheduler.QueryBuild(ticket.Value()).State == ExecutionBuildState::Pending &&
           std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    Require(scheduler.QueryBuild(ticket.Value()).State == ExecutionBuildState::Ready, "publication candidate not ready");
    struct HookState {
        AccessRegistry* Registry; ModuleGenerationOwner Provider; AccessBackingHandle Backing;
        GrantPublicationCase Scenario;
        bool RevokeSucceeded = false;
        std::size_t Applied = 0, Cancelled = 0;
    } hook{worlds.Accesses(), provider, backing.Value(), scenario};
    ExecutionPublicationHooks hooks;
    hooks.Context = &hook;
    hooks.BeforeExecutionSwap = [](void*) noexcept {};
    hooks.AfterExecutionSwap = [](void*) noexcept {};
    hooks.Cancel = [](void* p) noexcept { ++static_cast<HookState*>(p)->Cancelled; };
    hooks.TryClaimExecutionSwap = [](void* p) noexcept {
        auto& state = *static_cast<HookState*>(p);
        if (state.Scenario == GrantPublicationCase::RevokeInsideClaim)
            state.RevokeSucceeded = state.Registry->Revoke(state.Provider, state.Backing).IsSuccess();
        return true;
    };
    hooks.ApplyOwnerState = [](void* p) noexcept {
        auto& state = *static_cast<HookState*>(p); ++state.Applied;
        if (state.Scenario == GrantPublicationCase::RevokeAfterClaim)
            state.RevokeSucceeded = state.Registry->Revoke(state.Provider, state.Backing).IsSuccess();
        return state.Scenario != GrantPublicationCase::OwnerFailure;
    };
    Require(scheduler.QueuePublication(ticket.Value(), hooks).IsSuccess(), "publication queue failed");
    if (scenario == GrantPublicationCase::RevokeBefore)
        Require(worlds.Accesses()->Revoke(provider, backing.Value()).IsSuccess(), "publication revoke failed");
    if (scenario == GrantPublicationCase::PrepareBefore) session->Prepare();
    if (scenario == GrantPublicationCase::RetireBefore) session->Retire();
    if (scenario == GrantPublicationCase::GenerationBefore) {
        Require(worlds.RemoveStaticModuleBinding(provider.Module) &&
            worlds.InstallStaticModuleBinding({provider.Module, provider.CodeGeneration + 1}), "provider change failed");
    }
    if (scenario == GrantPublicationCase::Cancel) scheduler.CancelBuild(ticket.Value());
    static_cast<void>(scheduler.Run(1));
    const bool accepted = scenario == GrantPublicationCase::Success || scenario == GrantPublicationCase::RevokeAfterClaim;
    const auto status = scheduler.QueryBuild(ticket.Value());
    if (accepted) {
        Require(status.State == ExecutionBuildState::Published &&
            runs == (scenario == GrantPublicationCase::Success ? 1u : 0u) && binds == 1 && hook.Applied == 1,
            "publication qualification was confused with runtime invocation authority");
        if (scenario == GrantPublicationCase::Success) {
            Require(scheduler.Run(1).IsSuccess() && runs == 2 && binds == 1, "active plan rebound during reuse");
        } else {
            Require(hook.RevokeSucceeded && !worlds.BuildRuntimePlanSnapshot(2, ledger.get()),
                "claim-winning publication delayed Revoke or reopened new admission");
        }
    } else Require(status.State != ExecutionBuildState::Published && runs == 0,
        "a Grant revoked after snapshot/compile was still published and executed");
    if (scenario == GrantPublicationCase::RevokeInsideClaim)
        Require(hook.RevokeSucceeded && hook.Applied == 0, "claim callback Revoke reached irreversible owner apply");
    if (!accepted && scenario != GrantPublicationCase::Cancel && scenario != GrantPublicationCase::OwnerFailure)
        Require(status.Failure && status.Failure->Code() == "scheduler.access_grant_stale",
            "stale publication did not retain its structured failure");
    if (!accepted) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        do {
            scheduler.DrainRetiredPublications();
            if (retainedSet.use_count() <= originalOwners) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } while (std::chrono::steady_clock::now() < end);
        Require(retainedSet.use_count() <= originalOwners, "failed/cancelled candidate retained extra Grant owners");
    }
}

void TestGrantRelatedPublications() {
    auto created = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(created.IsSuccess(), "related publication budget failed");
    std::shared_ptr<BudgetLedger> ledger = std::move(created.Value());
    EventLog events;
    WorldManager worlds(events);
    ModuleManager modules(events, nullptr, TestHostInterfaceSupport());
    Executor executor;
    Scheduler scheduler(executor, events);
    Require(worlds.BindHostAccessRegistry(917, ledger).IsSuccess(), "related directory failed");
    RuntimeChangeCoordinator changes(modules, worlds, scheduler);
    Require(scheduler.RegisterRootSystemHost(worlds.GetStaticSystemHost()) &&
        scheduler.RegisterScopeProvider(worlds.ScopeProvider()), "related root registration failed");
    int boundary = 0;
    Require(scheduler.SetEpochBoundaryHandler({&boundary, [](void*) noexcept {}, [](void*) noexcept {}, {},
        [](void*) noexcept { return true; }}).IsSuccess(), "related boundary failed");
    const ModuleGenerationOwner provider{{51, 1}, 1}, consumer{{52, 1}, 1};
    Require(worlds.InstallStaticModuleBinding(provider).IsSuccess(), "related provider failed");
    auto storage = std::make_shared<std::array<std::uint64_t, 4>>();
    const std::array<AccessRange, 1> ranges{{{0, 32}}};
    auto backing = worlds.Accesses()->RegisterNative({provider, MakeStaticAsyncScopeIdentity(provider), storage->data(),
        32, 8, 1, ranges, std::make_shared<int>(1), storage,
        [](const void*, const AccessConsumer&, std::uint32_t) -> std::uint32_t { return 1; }});
    Require(backing.IsSuccess(), "related backing failed");
    std::array<WorldHandle, 2> handles;
    std::array<std::unique_ptr<WorldCommandSystemHost>, 2> hosts;
    std::array<std::size_t, 2> binds{}, runs{};
    for (std::size_t i = 0; i < handles.size(); ++i) {
        auto world = worlds.CreateWorld("Related", ValidationMode::Safe, WorldModuleMode::Manual);
        Require(world && worlds.InstallModuleBinding(world.Value(), consumer), "related World failed");
        handles[i] = world.Value();
        hosts[i] = std::make_unique<WorldCommandSystemHost>("Related.Commands", consumer);
        Require(hosts[i]->Connect(*worlds.GetWorldSystemHost(handles[i])).IsSuccess(), "related connect failed");
        auto update = hosts[i]->BeginUpdate();
        Require(update.Bind<GrantCommand>({.Name = "Related.Read"}, GrantCommand{worlds.Accesses(), backing.Value(),
            AsyncScopeIdentity::World(handles[i]), &binds[i], &runs[i]}) && update.Commit(), "related Bind failed");
    }
    auto snapshot = worlds.BuildRuntimePlanSnapshot(1, ledger.get());
    Require(snapshot.IsSuccess(), "related baseline snapshot failed");
    auto baseline = scheduler.SubmitPlan(snapshot.Value());
    Require(baseline.IsSuccess(), "related baseline submit failed");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (scheduler.QueryBuild(baseline.Value()).State == ExecutionBuildState::Pending &&
        std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    Require(scheduler.QueuePublication(baseline.Value()) && scheduler.Run(1), "related baseline publication failed");
    auto first = changes.RequestValidationMode(handles[0], ValidationMode::Debug);
    auto second = changes.RequestValidationMode(handles[1], ValidationMode::Debug);
    Require(first && second, "related real owner requests failed");
    const auto queue = [&](RuntimeChangeTicket ticket, bool allowReady) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        RuntimeChangeStatus state;
        do {
            state = changes.Poll(ticket);
            if (state.State == RuntimeChangeState::Queued || state.State == RuntimeChangeState::Failed ||
                (allowReady && state.State == RuntimeChangeState::ReadyToPublish)) return state;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } while (std::chrono::steady_clock::now() < end);
        return state;
    };
    Require(queue(first.Value(), false).State == RuntimeChangeState::Queued, "first related owner failed to queue");
    auto waiting = queue(second.Value(), true);
    Require(waiting.State == RuntimeChangeState::ReadyToPublish, "related owner bypassed closure reservation");
    ErrorIs(scheduler.ReservePublication(waiting.BuildTicket), "scheduler.publication_closure_busy");
    Require(changes.Cancel(second.Value()).IsSuccess(), "waiting related owner could not cancel");
    changes.PrepareControlThread();
    Require(scheduler.Run(1).IsSuccess(), "first related owner failed to publish");
    changes.CompletePublicationsAtEpochBoundary(); changes.PrepareControlThread();
    Require(changes.Query(first.Value()).State == RuntimeChangeState::Published &&
        changes.Query(second.Value()).State == RuntimeChangeState::Cancelled &&
        worlds.Get(handles[0])->Validation == ValidationMode::Debug && worlds.Get(handles[1])->Validation == ValidationMode::Safe,
        "related cancellation changed an unrelated resident World or stranded the winning owner");
    Require(runs[0] > 0 && runs[1] > 0, "related plan lost resident command ownership");
}

void TestDetachedPublicationOwner() {
    auto created = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(created.IsSuccess(), "detached owner budget failed");
    std::shared_ptr<BudgetLedger> ledger = std::move(created.Value());
    EventLog events;
    Executor executor;
    Scheduler scheduler(executor, events);
    std::shared_ptr<const RuntimePlanSnapshot> snapshot;
    std::size_t binds = 0, runs = 0;
    {
        WorldManager worlds(events);
        ModuleManager modules(events, nullptr, TestHostInterfaceSupport());
        RuntimeChangeCoordinator changes(modules, worlds, scheduler);
        Require(worlds.BindHostAccessRegistry(918, ledger).IsSuccess(), "late directory binding failed");
        const ModuleGenerationOwner owner{{61, 1}, 1};
        Require(worlds.InstallStaticModuleBinding(owner).IsSuccess(), "detached owner install failed");
        auto storage = std::make_shared<std::array<std::uint64_t, 4>>();
        const std::array<AccessRange, 1> ranges{{{0, 32}}};
        auto backing = worlds.Accesses()->RegisterNative({owner, MakeStaticAsyncScopeIdentity(owner), storage->data(),
            32, 8, 1, ranges, std::make_shared<int>(1), storage,
            [](const void*, const AccessConsumer&, std::uint32_t) -> std::uint32_t { return 1; }});
        Require(backing.IsSuccess(), "detached backing failed");
        SchedulerSystemHost host("Detached.Commands", owner);
        Require(host.Connect(worlds.GetStaticSystemHost()).IsSuccess(), "detached connect failed");
        auto update = host.BeginUpdate();
        Require(update.Bind<GrantCommand>({.Name = "Detached.Read"}, GrantCommand{worlds.Accesses(), backing.Value(),
            MakeStaticAsyncScopeIdentity(owner), &binds, &runs}) && update.Commit(), "detached Bind failed");
        auto plan = worlds.BuildRuntimePlanSnapshot(1, ledger.get());
        Require(plan.IsSuccess(), "detached snapshot failed");
        snapshot = std::move(plan).Value();
    }
    int boundary = 0;
    Require(scheduler.SetEpochBoundaryHandler({&boundary, [](void*) noexcept {}, [](void*) noexcept {}, {},
        [](void*) noexcept { return true; }}).IsSuccess(), "detached boundary failed");
    auto ticket = scheduler.SubmitPlan(snapshot);
    Require(ticket.IsSuccess(), "detached submit failed");
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (scheduler.QueryBuild(ticket.Value()).State == ExecutionBuildState::Pending &&
        std::chrono::steady_clock::now() < end) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    Require(scheduler.QueuePublication(ticket.Value()).IsSuccess(), "detached queue failed");
    static_cast<void>(scheduler.Run(1));
    const auto status = scheduler.QueryBuild(ticket.Value());
    Require(status.State == ExecutionBuildState::Failed && status.Failure &&
        status.Failure->Code() == "scheduler.access_grant_stale" && runs == 0,
        "detached WorldManager was dereferenced or authorized by its surviving snapshot");
}

struct NativeRequest { AccessBackingHandle Backing; AccessMode Mode; std::uint32_t Partition = 0; };
using NativeGrants = std::vector<std::shared_ptr<const AccessRegistry::Grant>>;
using NativeBody = std::function<CommandResult(CommandRunContext&, const NativeGrants&)>;
struct NativeDataCommand {
    AccessRegistry* Registry;
    AsyncScopeIdentity Scope;
    std::vector<NativeRequest> Requests;
    NativeBody Body;
    NativeGrants Grants;
    Result<void> Bind(CommandBindContext& context) {
        for (const auto& request : Requests) {
            auto grant = Registry->BindNativeCommand(context, Scope, request.Backing, 1, request.Partition, request.Mode);
            if (!grant) return Result<void>::Failure(grant.GetError());
            Grants.push_back(std::move(grant).Value());
        }
        return Result<void>::Success();
    }
    CommandResult Run(CommandRunContext& context) { return Body(context, Grants); }
};
struct NativeFixture {
    EventLog Events;
    WorldManager Worlds{Events};
    ModuleManager Modules{Events, nullptr, TestHostInterfaceSupport()};
    Executor Execution;
    Scheduler Scheduling{Execution, Events};
    std::unique_ptr<RuntimeChangeCoordinator> Changes;
    std::shared_ptr<BudgetLedger> Ledger;
    ModuleGenerationOwner Provider{{51, 1}, 1}, Consumer{{52, 1}, 1};
    std::shared_ptr<std::array<std::uint64_t, 8>> Data = std::make_shared<std::array<std::uint64_t, 8>>();
    std::shared_ptr<AccessProviderSession> Session;
    AccessBackingHandle Backing;
    explicit NativeFixture(AsyncTaskGroupRuntimeConfig config = {}) : Execution(config) {
        auto budget = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
        Require(budget.IsSuccess(), "native budget failed"); Ledger = std::move(budget.Value());
        Require(Worlds.BindHostAccessRegistry(920, Ledger) && Worlds.InstallStaticModuleBinding(Provider) &&
            Worlds.InstallStaticModuleBinding(Consumer), "native fixture owner setup failed");
        Changes = std::make_unique<RuntimeChangeCoordinator>(Modules, Worlds, Scheduling);
        auto session = Worlds.Accesses()->CreateProviderSession(Provider, MakeStaticAsyncScopeIdentity(Provider));
        Require(session.IsSuccess(), "native session setup failed"); Session = std::move(session).Value(); Session->Publish();
        Backing = Register(Data);
        for (std::size_t i = 0; i < Data->size(); ++i) (*Data)[i] = i + 10;
    }
    AccessBackingHandle Register(const std::shared_ptr<std::array<std::uint64_t, 8>>& data) {
        const std::array<AccessRange, 2> ranges{{{0, 32}, {32, 64}}};
        auto backing = Worlds.Accesses()->RegisterNative({Provider, MakeStaticAsyncScopeIdentity(Provider), data->data(),
            64, 8, 1, ranges, std::make_shared<int>(1), data,
            [](const void*, const AccessConsumer&, std::uint32_t) -> std::uint32_t { return 1; }, Session});
        Require(backing.IsSuccess(), "native backing failed"); return backing.Value();
    }
    CommandPackage<SchedulerCommand> Package(std::vector<NativeRequest> requests, NativeBody body) {
        SchedulerSystemHost host("Native.Data", Consumer);
        Require(host.Connect(Worlds.GetStaticSystemHost()).IsSuccess(), "native host connect failed");
        auto update = host.BeginUpdate();
        Require(update.Bind<NativeDataCommand>({.Name = "Native.Batch"}, NativeDataCommand{Worlds.Accesses(),
            MakeStaticAsyncScopeIdentity(Consumer), std::move(requests), std::move(body)}) && update.Commit(),
            "native bind registration failed");
        HostBuildContext context; const std::array providers{Provider, Consumer};
        Require(context.SetCapabilityProviderScope(providers).IsSuccess(), "native closure failed");
        auto package = Worlds.GetStaticSystemHost().BuildPlanChild(host, context);
        Require(package.IsSuccess(), "native bind translation failed"); return std::move(package).Value();
    }
    CompiledExecutionGraph Compile(const CommandPackage<SchedulerCommand>& package) {
        auto compiled = Execution.Compile(package, AmbiguousAccessPolicy::Reject);
        Require(compiled.IsSuccess(), "native compilation failed"); return std::move(compiled).Value();
    }
    AsyncRuntimeGrant TaskGrant(std::uint32_t executing = 2) const {
        AsyncRuntimeGrant grant;
        grant.Scope = MakeStaticAsyncScopeIdentity(Consumer);
        grant.GrantedFeatures = AsyncHostFeatureBit(AsyncHostFeature::TaskGroup);
        grant.QueueDepth = 1; grant.MaxAdmittedTasks = 8; grant.MaxExecutingTasks = executing;
        grant.MaxNestedDepth = 4; grant.WorkBudgetBytes = 16384; grant.ResultBudgetBytes = 1024;
        grant.PackageRevision = 1; grant.PolicyRevision = AsyncHostPolicyRevision;
        grant.DeclarationHash = 11; grant.ManifestFingerprint = 12; grant.PlanInputFingerprint = 13;
        TestAttachHostSelection(grant);
        grant.PlanFingerprint = ComputeAsyncRuntimePlanFingerprint(Consumer, grant);
        return grant;
    }
    std::shared_ptr<CompiledExecutionPartition> CompileTasks(const CommandPackage<SchedulerCommand>& package,
        std::uint32_t executing = 2, std::uint64_t features = 0) {
        auto grant = TaskGrant(executing);
        if (features) { grant.GrantedFeatures = features; TestAttachHostSelection(grant);
            grant.PlanFingerprint = ComputeAsyncRuntimePlanFingerprint(Consumer, grant); }
        RuntimePlanPublicationMetadata publication;
        publication.Scope = RuntimePlanUnitScopeKind::Static; publication.AsyncScope = grant.Scope;
        publication.ModulePins = {{Provider, ModuleGenerationPolicy::MultiGeneration, true},
            {Consumer, ModuleGenerationPolicy::MultiGeneration, true, grant.GrantedFeatures, grant}};
        const PlanUnitId id{MakeTypeId("test.native.task.unit"), 920, 1};
        const PlanUnitRevision revision{1}; const ExecutionPlanVersion version{1, 1, 1};
        auto unit = RuntimePlanUnit::Create(id, revision,
            MakePlanUnitFingerprint(id, revision, version, package, RuntimePlanValidationMode::Inherit, publication),
            version, std::nullopt, package, RuntimePlanValidationMode::Inherit, publication);
        Require(unit.IsSuccess(), "native Task unit failed");
        ExecutionPartitionPlan plan;
        plan.Id = {701}; plan.Fingerprint = {702}; plan.Commands = package; plan.Units = {unit.Value()};
        auto compiled = Execution.Compile(plan);
        Require(compiled.IsSuccess(), "native Task partition failed");
        return std::move(compiled).Value();
    }
};
void NativeRejected(const ExecutionReport& report, const char* code) {
    Require(!report.CoreFatal && report.Failed == 1 && report.Executed == 0 && report.Issues.size() == 1 &&
        report.Issues[0].Result.Code() == code, "native refusal lost structured failure or invoked callback");
}
void TestPublicAccessRunAdapter(AccessMode mode) {
    auto observation = std::make_shared<async_task_group_runtime_test::CostObservation>();
    async_task_group_runtime_test::ObserveNewRuntimes(observation);
    NativeFixture f;
    async_task_group_runtime_test::ObserveNewRuntimes({});
    auto opened = service::SharedLibrary::Open(TYE_STRUCTURED_TASK_C_CONSUMER_PATH);
    Require(opened.IsSuccess(), "public access C DSO open failed");
    auto symbol = opened.Value().FindSymbol("ExerciseNativeAccessTask");
    Require(symbol.IsSuccess(), "public access C DSO entry missing");
    std::uint32_t (*run)(const TyeAbiHostExtensionQueryApi*, TyeAccessGrant, TyeAccessGrant, std::uint32_t, std::uint64_t, TyeAbiModuleError*);
    auto address = symbol.Value(); std::memcpy(&run, &address, sizeof(run));
    auto privateSymbol = opened.Value().FindSymbol("ExerciseStructuredTask");
    Require(privateSymbol.IsSuccess(), "private nested C DSO entry missing");
    std::uint32_t (*runPrivate)(const TyeAbiHostExtensionQueryApi*, TyeAbiModuleError*) = nullptr;
    address = privateSymbol.Value(); std::memcpy(&runPrivate, &address, sizeof(runPrivate));
    unsigned calls = 0;
    auto package = f.Package({{f.Backing, mode, 0}, {f.Backing, AccessMode::Read, 1}},
        [&](CommandRunContext& context, const NativeGrants& grants) {
            const auto query = MakeCAbiHostExtensionQuery(TYE_ABI_HOST_SCOPE_COMMAND_RUN, &context, true);
            TyeAbiModuleError error{};
            const auto count = [&] { return observation->Values[static_cast<unsigned>(async_task_group_runtime_test::Cost::NativeAccessAllocations)].load(); };
            const auto bytes = [&] { return observation->Values[static_cast<unsigned>(async_task_group_runtime_test::Cost::NativeAccessReservedBytes)].load(); };
            const auto before = count(), beforeBytes = bytes();
            Require(runPrivate(&query, &error) && count() == before && bytes() == beforeBytes,
                "private nested tasks from an access-enabled parent allocated a native ledger or failed reclaim");
            if (!run(&query, grants[0]->Handle(), grants[1]->Handle(), static_cast<std::uint32_t>(mode),
                grants[0]->Range().End - grants[0]->Range().Begin, &error)) {
                std::cerr << "public access: " << error.Code << '\n';
                return CommandResult::Failure(Severity::RecoverableError, "test.public_access_failed", error.Code);
            }
            Require(count() > before && bytes() > beforeBytes,
                "nonempty delegated Task did not charge its actual native ledger");
            ++calls; return CommandResult::Success();
        });
    package.CodeLifetimes.push_back(opened.Value().CodeLifetime());
    auto partition = f.CompileTasks(package, 1, TYE_ABI_ASYNC_FEATURE_STRUCTURED_TASK | TYE_ABI_ASYNC_FEATURE_ACCESS_GRANT);
    ActiveExecutionSet execution; execution.PlanGeneration = 1; execution.Partitions.push_back(partition);
    for (unsigned epoch = 0; epoch < 2; ++epoch) {
        const auto report = f.Execution.Execute(execution, {});
        Require(report.Failed == 0 && calls == epoch + 1 && (*f.Data)[0] == 321, "public Access/Task adapter did not execute");
    }
}
void TestNativeInvocationData() {
    NativeFixture f;
    std::size_t runs = 0;
    HostNativeBorrowToken previous;
    auto package = f.Package({{f.Backing, AccessMode::Write, 0}, {f.Backing, AccessMode::Read, 1}},
        [&](CommandRunContext& context, const NativeGrants& grants) {
            ++runs;
            if (previous.Invocation) ErrorIs(AsyncCommandContext::ReleaseNative(context, previous), "access.borrow_stale");
            auto read = AsyncCommandContext::BorrowNative(context, grants[1], 0, 32, CommandAccessMode::Read);
            Require(read && read.Value().ReadData && !read.Value().WriteData && read.Value().ByteExtent == 32 &&
                read.Value().LayoutRevision == 1, "native Read returned writable or wrong view");
            const auto* values = reinterpret_cast<const std::uint64_t*>(read.Value().ReadData);
            Require(values[0] == 14 && values[3] == 17, "native batch read did not expose actual storage");
            ErrorIs(AsyncCommandContext::BorrowNative(context, grants[1], 0, 8, CommandAccessMode::Write), "access.mode_denied");
            ErrorIs(AsyncCommandContext::BorrowNative(context, grants[0], 31, 2, CommandAccessMode::Read), "access.borrow_range_invalid");
            ErrorIs(AsyncCommandContext::BorrowNative(context, grants[0], ~std::uint64_t{0}, 8, CommandAccessMode::Read), "access.borrow_range_invalid");
            ErrorIs(AsyncCommandContext::BorrowNative(context, {}, 0, 8, CommandAccessMode::Read), "access.grant_not_admitted");
            auto foreign = detail::CommandRunContextHostAccess::Create(context.Command(), {}, context.Execution());
            ErrorIs(AsyncCommandContext::BorrowNative(foreign, grants[0], 0, 8, CommandAccessMode::Read), "async.command_context_unbound");
            auto write = AsyncCommandContext::BorrowNative(context, grants[0], 0, 32, CommandAccessMode::Write);
            Require(write && write.Value().WriteData, "native Write failed");
            auto* output = reinterpret_cast<std::uint64_t*>(write.Value().WriteData);
            for (std::size_t i = 0; i < 4; ++i) output[i] += 100;
            ErrorIs(AsyncCommandContext::BorrowNative(context, grants[0], 8, 8, CommandAccessMode::Read), "access.borrow_busy");
            Require(AsyncCommandContext::ReleaseNative(context, read.Value().Token).IsSuccess(), "native explicit release failed");
            ErrorIs(AsyncCommandContext::ReleaseNative(context, read.Value().Token), "access.borrow_stale");
            previous = write.Value().Token; // deliberate omission: original Finish owns cleanup
            return CommandResult::Success();
        });
    const auto baseline = f.Ledger->Snapshot().Global.ChargedBytes;
    f.Ledger->CloseOrdinaryAdmission();
    Require(!f.Execution.Compile(package, AmbiguousAccessPolicy::Reject) &&
        f.Ledger->Snapshot().Global.ChargedBytes == baseline, "native compile refusal retained budget");
    f.Ledger->OpenOrdinaryAdmission();
    {
        auto graph = f.Compile(package);
        Require(f.Ledger->Snapshot().Global.ChargedBytes >= baseline + sizeof(HostNativeCommandInvocation),
            "native invocation storage was not pre-budgeted");
        for (unsigned i = 0; i < 2; ++i) {
            const auto report = f.Execution.Execute(graph, {});
            Require(report.Failed == 0 && report.Executed == 1 && !report.CoreFatal, "native data callback failed");
        }
        Require(runs == 2 && (*f.Data)[0] == 210 && (*f.Data)[3] == 213 && (*f.Data)[4] == 14,
            "native batch wrote outside range or lost repeated use");
    }
    Require(f.Ledger->Snapshot().Global.ChargedBytes == baseline, "native graph retirement retained invocation budget");

    auto slot = HostNativeCommandInvocation::Create(package.HostAccessGrants().front());
    Require(slot.IsSuccess(), "internal identity slot creation failed");
    const auto set = package.HostAccessGrants().front();
    const auto grant = set->Entries()[0].Grant;
    auto context = detail::CommandRunContextHostAccess::Create(set->Command(), {}, {71, 91, set->Command().Host,
        set->Command().Slot, set->Command().Generation}, {72, 73, f.Consumer, {}});
    AsyncCommandInvocationBinding binding;
    binding.Node.Origin = set->Command(); binding.Owner = f.Consumer; binding.World = set->Scope();
    binding.ExecutionSet = 71; binding.PlanGeneration = 72; binding.Partition = 73; binding.Epoch = 91;
    binding.NativeAccess = slot.Value().get();
    auto wrong = binding; wrong.World = AsyncScopeIdentity::World({99, 1});
    {
        detail::AsyncCommandInvocationScope invocation(context, wrong);
        ErrorIs(invocation.ClaimNativeAccess(), "access.invocation_identity_mismatch");
    }
    wrong = binding; ++wrong.Node.Origin.Generation;
    {
        detail::AsyncCommandInvocationScope invocation(context, wrong);
        ErrorIs(invocation.ClaimNativeAccess(), "access.invocation_identity_mismatch");
    }
    {
        detail::AsyncCommandInvocationScope invocation(context, binding);
        Require(invocation.ClaimNativeAccess().IsSuccess(), "native invocation claim failed");
        ErrorIs(invocation.ClaimNativeAccess(), "access.invocation_already_claimed");
        auto view = AsyncCommandContext::BorrowNative(context, grant, 0, 8, CommandAccessMode::Write);
        Require(view.IsSuccess(), "native callback borrow failed");
        Require(invocation.Finish() && invocation.Finish(), "native Finish is not idempotent");
        ErrorIs(AsyncCommandContext::BorrowNative(context, grant, 0, 8, CommandAccessMode::Read), "async.command_context_unbound");
        ErrorIs(AsyncCommandContext::ReleaseNative(context, view.Value().Token), "async.command_context_unbound");
    }
    try {
        detail::AsyncCommandInvocationScope invocation(context, binding);
        Require(invocation.ClaimNativeAccess().IsSuccess(), "exception scope claim failed");
        Require(AsyncCommandContext::BorrowNative(context, grant, 0, 8, CommandAccessMode::Write).IsSuccess(),
            "exception scope borrow failed");
        throw std::runtime_error("controlled scope unwind");
    } catch (const std::runtime_error& error) {
        Require(std::string_view(error.what()) == "controlled scope unwind", "native exception scope failed before unwind");
    }
    {
        detail::AsyncCommandInvocationScope invocation(context, binding);
        Require(invocation.ClaimNativeAccess().IsSuccess(), "scope unwind retained physical claim");
        std::array<HostNativeBorrowToken, 256> tokens;
        const auto readGrant = set->Entries()[1].Grant;
        for (auto& token : tokens) {
            auto read = AsyncCommandContext::BorrowNative(context, readGrant, 0, 8, CommandAccessMode::Read);
            Require(read.IsSuccess(), "bounded read borrow rejected early"); token = read.Value().Token;
        }
        ErrorIs(AsyncCommandContext::BorrowNative(context, readGrant, 0, 8, CommandAccessMode::Read), "access.borrow_capacity");
        Require(AsyncCommandContext::ReleaseNative(context, tokens[0]).IsSuccess(), "borrow capacity release failed");
        auto replacement = AsyncCommandContext::BorrowNative(context, readGrant, 0, 8, CommandAccessMode::Read);
        Require(replacement && replacement.Value().Token != tokens[0], "borrow slot reuse resurrected token");
        ErrorIs(AsyncCommandContext::ReleaseNative(context, tokens[0]), "access.borrow_stale");
    }
}
void TestRetainedNativeClaimOwner() {
    NativeFixture f;
    auto package = f.Package({{f.Backing, AccessMode::Read}}, [](CommandRunContext&, const NativeGrants&) {
        return CommandResult::Success();
    });
    const auto set = package.HostAccessGrants().front();
    const auto baseline = f.Ledger->Snapshot().Global.ChargedBytes;
    auto prepared = HostNativeCommandInvocation::Create(set);
    Require(prepared.IsSuccess(), "retained claim slot preparation failed");
    auto slot = std::move(prepared).Value();
    const auto claim = [&](std::uint64_t epoch) {
        return slot->Claim(set->Command(), set->Owner(), set->Scope(), 71, 72, 73, epoch);
    };
    Require(claim(1).IsSuccess(), "first retained claim failed");
    auto old = slot->ClaimOwner();
    auto held = old->RetainPhysicalUse();
    Require(held.IsSuccess(), "physical use retention failed");
    auto borrow = slot->Borrow(set->Entries()[0].Grant.get(), 0, 8, CommandAccessMode::Read);
    Require(borrow.IsSuccess(), "first retained callback borrow failed");
    slot->Finish();
    ErrorIs(old->RetainPhysicalUse(), "access.invocation_closed");

    {
    auto readGraph = f.Compile(package);
    auto writer = f.Compile(f.Package({{f.Backing, AccessMode::Write}}, [](CommandRunContext& context, const NativeGrants& grants) {
        auto view = AsyncCommandContext::BorrowNative(context, grants[0], 0, 8, CommandAccessMode::Write);
        Require(view.IsSuccess(), "post-settlement writer borrow failed");
        *reinterpret_cast<std::uint64_t*>(view.Value().WriteData) = 901;
        return CommandResult::Success();
    }));
    NativeRejected(f.Execution.Execute(writer, {}), "access.physical_busy");
    Require(f.Execution.Execute(readGraph, {}).Failed == 0, "retained read incorrectly blocked compatible graph");
    const auto charged = f.Ledger->Snapshot().Global.ChargedBytes;
    f.Ledger->CloseOrdinaryAdmission();
    Require(!claim(2), "retained next admission bypassed closed budget");
    Require(!slot->ClaimOwner() && f.Ledger->Snapshot().Global.ChargedBytes == charged,
        "failed owner preparation changed callback or budget");
    f.Ledger->OpenOrdinaryAdmission();
    Require(claim(2).IsSuccess(), "compatible next admission blocked on old callback slot");
    auto current = slot->ClaimOwner();
    Require(current != old, "next admission overwrote retained owner");
    ErrorIs(slot->Release(borrow.Value().Token), "access.borrow_stale");
    ErrorIs(current->ReleasePhysicalUse(held.Value()), "access.use_stale");

    std::array<HostNativeUseToken, 256> tokens;
    for (auto& token : tokens) {
        auto use = current->RetainPhysicalUse();
        Require(use.IsSuccess(), "bounded physical use preparation failed"); token = use.Value();
    }
    ErrorIs(current->RetainPhysicalUse(), "access.use_capacity");
    for (auto token : tokens) Require(current->ReleasePhysicalUse(token).IsSuccess(), "physical use return failed");
    ErrorIs(current->ReleasePhysicalUse(tokens[0]), "access.use_stale");
    // Old use settles without calling its closed callback again. This must not
    // release the independent current callback's root claim.
    bool settled = false;
    std::thread childExit([&] { settled = old->ReleasePhysicalUse(held.Value()).IsSuccess(); });
    childExit.join();
    Require(settled, "retained physical use did not settle from its own epilogue");
    NativeRejected(f.Execution.Execute(writer, {}), "access.physical_busy");
    slot->Finish();
    Require(f.Execution.Execute(writer, {}).Failed == 0 && (*f.Data)[0] == 901,
        "closed retained reference unnecessarily kept physical occupancy");
    // Owner references remain alive, as a payload/code pin may remain after
    // UseExited. They must retain storage and budget, not access occupancy.
    const auto beforeSlotDrop = f.Ledger->Snapshot().Global.ChargedBytes;
    slot.reset();
    Require(f.Ledger->Snapshot().Global.ChargedBytes == beforeSlotDrop - sizeof(HostNativeCommandInvocation),
        "slot destruction refunded still-retained claim/recipe budget");
    ErrorIs(old->ReleasePhysicalUse(held.Value()), "access.use_stale");
    old.reset(); current.reset();
    }
    Require(f.Ledger->Snapshot().Global.ChargedBytes == baseline, "claim owner/recipe budget failed to converge");

    // Synchronous callbacks do not allocate a replacement owner every Epoch.
    auto reusable = HostNativeCommandInvocation::Create(set);
    Require(reusable.IsSuccess(), "reusable claim preparation failed");
    slot = std::move(reusable).Value();
    f.Ledger->CloseOrdinaryAdmission();
    for (std::uint64_t epoch = 3; epoch < 6; ++epoch) {
        Require(claim(epoch).IsSuccess(), "synchronous claim required a new allocation");
        slot->Finish();
    }
    f.Ledger->OpenOrdinaryAdmission();
}

void TestRetainedNativeWriter() {
    NativeFixture f;
    auto package = f.Package({{f.Backing, AccessMode::Write}}, [](CommandRunContext&, const NativeGrants&) {
        return CommandResult::Success();
    });
    const auto set = package.HostAccessGrants().front();
    auto prepared = HostNativeCommandInvocation::Create(set);
    Require(prepared.IsSuccess(), "retained writer preparation failed");
    auto slot = std::move(prepared).Value();
    const auto claim = [&](std::uint64_t epoch) {
        return slot->Claim(set->Command(), set->Owner(), set->Scope(), 71, 72, 73, epoch);
    };
    Require(claim(1).IsSuccess(), "retained writer admission failed");
    auto owner = slot->ClaimOwner();
    auto use = owner->RetainPhysicalUse();
    Require(use.IsSuccess(), "retained writer use failed");
    slot->Finish();
    const auto budget = f.Ledger->Snapshot().Global.ChargedBytes;
    ErrorIs(claim(2), "access.physical_busy");
    Require(f.Ledger->Snapshot().Global.ChargedBytes == budget,
        "physical conflict retained the unsuccessfully prepared next owner");
    slot.reset(); // original compiled callback no longer exists
    auto read = f.Compile(f.Package({{f.Backing, AccessMode::Read}}, [](CommandRunContext&, const NativeGrants&) {
        return CommandResult::Success();
    }));
    NativeRejected(f.Execution.Execute(read, {}), "access.physical_busy");
    Require(owner->ReleasePhysicalUse(use.Value()).IsSuccess(), "writer exit required its old compiled callback");
    Require(f.Execution.Execute(read, {}).Failed == 0, "retained writer failed to return occupancy");
}

struct NativeTaskProbe {
    AsyncTaskGroupRuntime* Runtime = nullptr;
    CommandRunContext* ParentContext = nullptr; // only set while the parent is synchronously waiting
    std::mutex Mutex; std::condition_variable Condition;
    bool ReleaseInvoke = false, ReleaseDrop = false;
    std::atomic<unsigned> Started{0}, Drops{0}, DropEntered{0};
    std::atomic<bool> Valid{true};
    std::atomic<bool> ParentReturned{false};
    bool HoldInvoke = false, HoldDrop = false, AbandonEmpty = false;
    HostNativeBorrowToken Prior;
    bool Wait(bool drop) {
        std::unique_lock lock(Mutex);
        return Condition.wait_for(lock, std::chrono::seconds(2), [&] { return drop ? ReleaseDrop : ReleaseInvoke; });
    }
    void Release(bool drop) {
        std::scoped_lock lock(Mutex); (drop ? ReleaseDrop : ReleaseInvoke) = true; Condition.notify_all();
    }
};
struct NativeTaskPayload {
    std::shared_ptr<NativeTaskProbe> Probe;
    std::shared_ptr<const void> Grant;
    CommandAccessMode Mode;
    bool SpawnChild = false;
    static void Drop(void* value) {
        auto* payload = static_cast<NativeTaskPayload*>(value);
        auto probe = payload->Probe;
        ++probe->DropEntered;
        if (probe->HoldDrop && !probe->Wait(true)) probe->Valid = false;
        ++probe->Drops; delete payload;
    }
    static AsyncTaskOutcome Invoke(void* value, const AsyncTaskContext& context) noexcept {
        auto& payload = *static_cast<NativeTaskPayload*>(value);
        auto probe = payload.Probe;
        try {
            if (payload.SpawnChild) {
                AsyncTaskGroupRequest childRequest; childRequest.ParentGroup = context.Self.Group;
                childRequest.NativeAccess = {{payload.Grant, payload.Mode}};
                auto child = probe->Runtime->BeginTaskGroup(childRequest);
                Require(child.IsSuccess(), "in-flight descendant Begin failed");
                auto leaf = std::make_unique<NativeTaskPayload>(NativeTaskPayload{probe, payload.Grant, payload.Mode});
                AsyncTaskRequest work; work.Payload = {leaf.get(), &Drop, sizeof(NativeTaskPayload)};
                work.OwnedInvoke = &Invoke; work.NativeAccess = childRequest.NativeAccess;
                auto submitted = probe->Runtime->Submit(child.Value(), work);
                Require(submitted.IsSuccess(), "in-flight descendant Submit failed"); static_cast<void>(leaf.release());
                const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(1);
                while (!probe->Started && std::chrono::steady_clock::now() < end) std::this_thread::yield();
                Require(probe->Started == 1, "in-flight descendant did not start on its own permit");
                ErrorIs(probe->Runtime->Join(child.Value(), 1), "async.task_group_join_budget_exceeded");
                ErrorIs(probe->Runtime->BorrowNative(context, payload.Grant, 0, 8, CommandAccessMode::Read), "access.range_delegated");
                probe->ParentReturned = true;
                return AsyncTaskOutcome::Succeeded;
            }
            if (probe->ParentContext) ErrorIs(AsyncCommandContext::BorrowNative(*probe->ParentContext,
                payload.Grant, 0, 8, payload.Mode), "async.command_context_unbound");
            auto copied = context;
            ErrorIs(probe->Runtime->BorrowNative(copied, payload.Grant, 0, 8, payload.Mode), "access.task_context_unbound");
            auto view = probe->Runtime->BorrowNative(context, payload.Grant, 0, 8, payload.Mode);
            Require(view.IsSuccess(), "actual Task native borrow failed");
            Require((view.Value().WriteData != nullptr) == (payload.Mode == CommandAccessMode::Write), "Task read promoted to write");
            if (payload.Mode == CommandAccessMode::Write) *reinterpret_cast<std::uint64_t*>(view.Value().WriteData) = 1234;
            if (probe->Prior.Invocation) ErrorIs(probe->Runtime->ReleaseNative(context, probe->Prior), "access.borrow_stale");
            Require(probe->Runtime->ReleaseNative(context, view.Value().Token).IsSuccess(), "Task batch release failed");
            probe->Prior = view.Value().Token;
            ++probe->Started;
            if (probe->HoldInvoke && !probe->Wait(false)) probe->Valid = false;
            // Existing Running admission keeps its fixed rights after Cancel.
            Require(probe->Runtime->BorrowNative(context, payload.Grant, 0, 8, payload.Mode).IsSuccess(), "cancelled Running Task lost cleanup access");
            return AsyncTaskOutcome::Succeeded; // leave one borrow to epilogue
        } catch (const std::exception& e) {
            std::cerr << "native Task: " << e.what() << '\n'; probe->Valid = false; ++probe->Started;
            return AsyncTaskOutcome::Failed;
        }
    }
};
template<class Predicate> void NativeUntil(Predicate predicate, const char* message) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!predicate() && std::chrono::steady_clock::now() < end) std::this_thread::yield();
    Require(predicate(), message);
}

void TestCaptureWaitsForNativeExit(CommandAccessMode mode, unsigned closure) {
    std::unique_ptr<SessionFixture> object, clean;
    AsyncTaskGroupRuntimeConfig config; config.MaxJoinNanoseconds = 10'000'000;
    NativeFixture f(config);
    object = std::make_unique<SessionFixture>(f.Ledger.get());
    clean = std::make_unique<SessionFixture>(f.Ledger.get());
    object->ProbeProvider = object->RegisterStorage = true;
    ModuleDescriptorSnapshot metadata;
    metadata.AsyncPresent = true; metadata.Async.PackageRevision = 1;
    metadata.Async.DeclarationHash = metadata.Async.ManifestFingerprint = metadata.Async.PlanInputFingerprint = 1;
    auto& grant = metadata.Async.Grant;
    grant.GrantedFeatures = AsyncHostFeatureBit(AsyncHostFeature::AccessGrant);
    TestAttachHostSelection(grant);
    grant.MaxAdmittedTasks = grant.MaxExecutingTasks = grant.MaxNestedDepth = 1;
    grant.WorkBudgetBytes = grant.ResultBudgetBytes = 4096;
    auto pin = std::make_shared<int>(1);
    Require(f.Worlds.InstallStaticModuleBinding(f.Provider, metadata, pin).IsSuccess(), "capture provider metadata");
    const auto descriptor = [](SessionFixture& fixture, TypeId type) {
        auto value = fixture.Descriptor(type);
        value.CAbiLifecycle.Capture = [](void* p, const void*, TyeAbiStateWriter* writer,
            TyeAbiModuleError*) -> std::uint32_t {
            auto& self = *static_cast<SessionFixture*>(p); ++self.CaptureCalls;
            return writer->Write(writer->Context, self.Storage.data(), sizeof(self.Storage));
        };
        return value;
    };
    const auto busyDescriptor = descriptor(*object, 99001);
    Require(f.Worlds.AttachStaticControl({f.Provider, {}, busyDescriptor, pin}) &&
        f.Worlds.AttachStaticControl({f.Provider, {}, descriptor(*clean, 99002), pin}), "capture provider objects");
    const auto wire = object->Backing;
    const AccessBackingHandle backing{wire.Index, wire.Generation, wire.Provider};
    auto alias = f.Worlds.Accesses()->Alias(f.Provider, backing, 0, 16);
    Require(alias.IsSuccess(), "capture alias");
    auto task = std::make_shared<NativeTaskProbe>(); task->HoldInvoke = true;
    struct Unblock { std::shared_ptr<NativeTaskProbe> Task; ~Unblock() { Task->Release(false); } } unblock{task};
    AsyncTaskGroupHandle group;
    auto package = f.Package({{alias.Value(), mode == CommandAccessMode::Write ? AccessMode::Write : AccessMode::Read}},
        [&](CommandRunContext& context, const NativeGrants& grants) {
            auto begun = AsyncCommandContext::BeginNativeTaskGroup(context, {{grants[0], mode}});
            Require(begun.IsSuccess(), "capture TaskGroup Begin"); group = begun.Value();
            auto payload = std::make_unique<NativeTaskPayload>(NativeTaskPayload{task, grants[0], mode});
            AsyncTaskRequest request;
            request.Payload = {payload.get(), &NativeTaskPayload::Drop, sizeof(NativeTaskPayload)};
            request.OwnedInvoke = &NativeTaskPayload::Invoke; request.NativeAccess = {{grants[0], mode}};
            Require(AsyncCommandContext::Submit(context, group, request).IsSuccess(), "capture Task Submit");
            static_cast<void>(payload.release());
            NativeUntil([&] { return task->Started.load() == 1; }, "capture Task did not start");
            ErrorIs(AsyncCommandContext::Join(context, group, 1), "async.task_group_join_budget_exceeded");
            return CommandResult::Success();
        });
    auto compiled = f.CompileTasks(package); task->Runtime = compiled->TaskGroups();
    ActiveExecutionSet execution; execution.PlanGeneration = 91; execution.Partitions = {compiled};
    const auto parent = f.Execution.Execute(execution, {});
    Require(!parent.CoreFatal && parent.Failed == 1 && task->Valid && task->Drops == 0,
        "capture Task must remain physically active after bounded parent cleanup");
    auto otherWriter = f.Compile(f.Package({{backing, AccessMode::Write}},
        [](CommandRunContext&, const NativeGrants&) { return CommandResult::Success(); }));
    NativeRejected(f.Execution.Execute(otherWriter, {}), "access.physical_busy");
    if (closure == 1) Require(f.Worlds.Accesses()->Revoke(f.Provider, backing).IsSuccess(), "capture revoke");
    if (closure == 2) Require(f.Worlds.Accesses()->Release(f.Provider, backing) &&
        f.Worlds.Accesses()->Release(f.Provider, alias.Value()), "capture release views");
    auto quiesce = f.Worlds.PrepareInstanceQuiescence(f.Provider);
    Require(quiesce && !object->Session->AdmissionOpen(), "capture provider Prepare");
    const auto budget = f.Ledger->Snapshot().Global;
    auto captured = f.Worlds.CaptureQuiescedOwnedStateAtEpochBoundary(quiesce.Value());
    ErrorIs(captured, "access.physical_busy");
    Require(!object->CaptureCalls && !clean->CaptureCalls &&
        f.Ledger->Snapshot().Global.ChargedBytes == budget.ChargedBytes &&
        f.Ledger->Snapshot().Global.ReservedBytes == budget.ReservedBytes,
        "busy Capture must invoke no selected callback or allocate snapshot storage");
    Require(f.Worlds.AbortInstanceQuiescence(quiesce.Value()) && object->Session->AdmissionOpen(), "capture Abort reopens");
    task->Release(false);
    NativeUntil([&] { static_cast<void>(task->Runtime->PumpRetirement()); return !task->Runtime->Query(group); }, "capture Task retirement");
    Require(task->Valid && task->Drops == 1, "capture Task must retain access until its actual exit");
    if (closure == 0) Require(f.Execution.Execute(otherWriter, {}).Failed == 0, "capture writer recovery");

    // An independently registered session, even under the same owner, is not
    // selected by this Object snapshot and must not extend its drain set.
    const auto independent = f.Package({{f.Backing, AccessMode::Write}},
        [](CommandRunContext&, const NativeGrants&) { return CommandResult::Success(); });
    const auto set = independent.HostAccessGrants().front();
    auto invocation = HostNativeCommandInvocation::Create(set);
    Require(invocation.IsSuccess(), "independent capture claim preparation");
    Require(invocation.Value()->Claim(set->Command(), set->Owner(), set->Scope(), 71, 72, 73, 1).IsSuccess(),
        "independent capture physical claim");
    auto next = f.Worlds.PrepareInstanceQuiescence(f.Provider);
    Require(next.IsSuccess(), "capture retry Prepare");
    if (closure == 0 && mode == CommandAccessMode::Write) {
        std::atomic<bool> entered{false}, release{false};
        const auto gate = invocation.Value()->ClaimOwner()->Gate();
        std::thread holder([&] {
            std::lock_guard lock(gate->Mutex);
            entered.store(true, std::memory_order_release);
            const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (!release.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < until)
                std::this_thread::yield();
        });
        struct ReleaseGate {
            std::atomic<bool>& Release; std::thread& Holder;
            ~ReleaseGate() { Release.store(true, std::memory_order_release); Holder.join(); }
        } releaseGate{release, holder};
        NativeUntil([&] { return entered.load(std::memory_order_acquire); }, "capture gate holder did not enter");
        ErrorIs(f.Worlds.CaptureQuiescedOwnedStateAtEpochBoundary(next.Value()), "access.physical_busy");
        Require(!object->CaptureCalls && !clean->CaptureCalls, "gate contention must not invoke any Capture");
    }
    auto after = f.Worlds.CaptureQuiescedOwnedStateAtEpochBoundary(next.Value());
    invocation.Value()->Finish();
    Require(after && after.Value().StaticControls.size() == 2 && object->CaptureCalls == 1 && clean->CaptureCalls == 1 &&
        f.Worlds.AbortInstanceQuiescence(next.Value()), "capture after physical exit must produce the complete selected snapshot");
}

void TestNativeTaskLifetime(CommandAccessMode mode, bool nested) {
    AsyncTaskGroupRuntimeConfig config; config.MaxJoinNanoseconds = 10'000'000;
    NativeFixture f(config);
    auto probe = std::make_shared<NativeTaskProbe>(); probe->HoldInvoke = true; probe->HoldDrop = true;
    struct ReleaseOnExit { std::shared_ptr<NativeTaskProbe> Probe; ~ReleaseOnExit() { Probe->Release(false); Probe->Release(true); } } guard{probe};
    AsyncTaskGroupHandle group; unsigned calls = 0;
    auto package = f.Package({{f.Backing, mode == CommandAccessMode::Read ? AccessMode::Read : AccessMode::Write}},
        [&](CommandRunContext& context, const NativeGrants& grants) {
            if (++calls != 1) return CommandResult::Success();
            auto begun = AsyncCommandContext::BeginNativeTaskGroup(context, {{grants[0], mode}});
            Require(begun.IsSuccess(), "native Command group failed"); group = begun.Value();
            auto caller = std::make_unique<NativeTaskPayload>(NativeTaskPayload{probe, grants[0], mode, nested});
            AsyncTaskRequest work;
            work.Payload = {caller.get(), &NativeTaskPayload::Drop, sizeof(NativeTaskPayload)};
            work.OwnedInvoke = &NativeTaskPayload::Invoke; work.NativeAccess = {{grants[0], mode}};
            auto submitted = AsyncCommandContext::Submit(context, group, work);
            Require(submitted.IsSuccess(), "native Command Task submit failed"); static_cast<void>(caller.release());
            NativeUntil([&] { return probe->Started.load() == 1; }, "native Task did not start");
            ErrorIs(AsyncCommandContext::Join(context, group, 1), "async.task_group_join_budget_exceeded");
            ErrorIs(AsyncCommandContext::BorrowNative(context, grants[0], 0, 8, CommandAccessMode::Read), "access.range_delegated");
            return CommandResult::Success();
        });
    auto compiled = f.CompileTasks(package); probe->Runtime = compiled->TaskGroups();
    ActiveExecutionSet execution; execution.PlanGeneration = 81; execution.Partitions = {compiled};
    const auto first = f.Execution.Execute(execution, {});
    Require(!first.CoreFatal && first.Failed == 1 && probe->Valid, "parent callback did not retain its timed-out descendant");
    Require(!nested || probe->ParentReturned, "native parent Task did not return before its descendant");
    auto writer = f.Compile(f.Package({{f.Backing, AccessMode::Write}}, [](CommandRunContext&, const NativeGrants&) { return CommandResult::Success(); }));
    NativeRejected(f.Execution.Execute(writer, {}), "access.physical_busy");
    const auto next = f.Execution.Execute(execution, {});
    if (mode == CommandAccessMode::Read) Require(next.Failed == 0 && calls == 2, "retained read blocked compatible next Epoch");
    else NativeRejected(next, "access.physical_busy");
    std::weak_ptr<const void> originalCommand = package.Nodes.front().Command.Instance;
    execution.Partitions.clear(); compiled.reset(); package = {};
    Require(!originalCommand.expired(), "parent graph destruction lost running descendant code owner");
    probe->Release(false);
    NativeUntil([&] { return f.Execution.Execute(writer, {}).Failed == 0; }, "Task epilogue did not autonomously settle root use");
    // Old parent never runs again. Its original Host pump owns final payload cleanup.
    NativeUntil([&] { static_cast<void>(probe->Runtime->PumpRetirement()); return probe->DropEntered.load() >= 1; }, "native payload Drop did not start");
    Require(f.Execution.Execute(writer, {}).Failed == 0 && probe->Drops == 0 && !originalCommand.expired(),
        "delayed Drop held occupancy or lost original code owner");
    probe->Release(true);
    NativeUntil([&] { static_cast<void>(probe->Runtime->PumpRetirement()); return !probe->Runtime->Query(group); }, "native Task retirement did not converge");
    Require(probe->Valid && probe->Drops == (nested ? 2u : 1u), "native Task lifetime or payload ownership failed");
    NativeUntil([&] { return originalCommand.expired(); }, "native descendant code pin outlived final original cleanup");
}

void TestNativeTaskDelegation() {
    NativeFixture f;
    auto probe = std::make_shared<NativeTaskProbe>(); probe->HoldInvoke = true;
    struct Guard { std::shared_ptr<NativeTaskProbe> Probe; ~Guard() { Probe->Release(false); } } guard{probe};
    auto package = f.Package({{f.Backing, AccessMode::Write}, {f.Backing, AccessMode::Read, 1}},
        [&](CommandRunContext& context, const NativeGrants& grants) {
            probe->ParentContext = &context;
            const std::vector<HostNativeGrantUse> uses{{grants[0], CommandAccessMode::Write}};
            auto borrowed = AsyncCommandContext::BorrowNative(context, grants[0], 0, 8, CommandAccessMode::Write);
            Require(borrowed.IsSuccess(), "delegation parent borrow failed");
            ErrorIs(AsyncCommandContext::BeginNativeTaskGroup(context, uses), "access.borrow_busy");
            Require(AsyncCommandContext::ReleaseNative(context, borrowed.Value().Token).IsSuccess(), "delegation parent release failed");
            ErrorIs(AsyncCommandContext::BeginNativeTaskGroup(context, {{grants[1], CommandAccessMode::Write}}), "access.mode_denied");
            const auto before = f.Ledger->Snapshot().Global.ChargedBytes;
            f.Ledger->CloseOrdinaryAdmission();
            Require(!AsyncCommandContext::BeginNativeTaskGroup(context, uses), "group preparation ignored closed budget");
            f.Ledger->OpenOrdinaryAdmission();
            Require(f.Ledger->Snapshot().Global.ChargedBytes == before, "failed Begin retained native state/budget");
            auto group = AsyncCommandContext::BeginNativeTaskGroup(context, uses);
            Require(group.IsSuccess(), "native delegated group failed");
            ErrorIs(AsyncCommandContext::BeginNativeTaskGroup(context, uses), "access.range_delegated");
            ErrorIs(AsyncCommandContext::BorrowNative(context, grants[0], 0, 8, CommandAccessMode::Read), "access.range_delegated");
            auto caller = std::make_unique<NativeTaskPayload>(NativeTaskPayload{probe, grants[0], CommandAccessMode::Write});
            AsyncTaskRequest request;
            request.Payload = {caller.get(), &NativeTaskPayload::Drop, sizeof(NativeTaskPayload)};
            request.OwnedInvoke = &NativeTaskPayload::Invoke; request.NativeAccess = uses;
            const auto groupBudget = f.Ledger->Snapshot().Global.ChargedBytes;
            f.Ledger->CloseOrdinaryAdmission();
            Require(!AsyncCommandContext::Submit(context, group.Value(), request), "native Task storage ignored closed budget");
            f.Ledger->OpenOrdinaryAdmission();
            Require(probe->Drops == 0 && caller && f.Ledger->Snapshot().Global.ChargedBytes == groupBudget,
                "native storage budget refusal transferred payload or retained reservation");
            async_task_group_runtime_test::FailNextTaskRecordPublish();
            ErrorIs(AsyncCommandContext::Submit(context, group.Value(), request), "async.task_allocation_failed");
            Require(probe->Drops == 0 && f.Ledger->Snapshot().Global.ChargedBytes == groupBudget,
                "failed Submit transferred payload or retained native budget");
            auto submitted = AsyncCommandContext::Submit(context, group.Value(), request);
            Require(submitted.IsSuccess(), "native delegated Task failed"); static_cast<void>(caller.release());
            NativeUntil([&] { return probe->Started.load() == 1; }, "delegated Task did not run");
            auto second = std::make_unique<NativeTaskPayload>(NativeTaskPayload{probe, grants[0], CommandAccessMode::Write});
            request.Payload.Object = second.get();
            ErrorIs(AsyncCommandContext::Submit(context, group.Value(), request), "access.range_delegated");
            probe->Release(false);
            Require(AsyncCommandContext::Join(context, group.Value()).IsSuccess(), "native delegated Join failed");
            auto reclaimed = AsyncCommandContext::ReclaimNativePayload(context, submitted.Value());
            Require(reclaimed.IsSuccess(), "native payload Reclaim failed");
            reclaimed.Value().Payload.Drop(reclaimed.Value().Payload.Object);
            auto restored = AsyncCommandContext::BorrowNative(context, grants[0], 0, 8, CommandAccessMode::Write);
            Require(restored.IsSuccess(), "Join did not restore parent range");
            Require(AsyncCommandContext::ReleaseNative(context, restored.Value().Token).IsSuccess(), "restored parent release failed");
            auto empty = AsyncCommandContext::BeginNativeTaskGroup(context, uses);
            Require(empty.IsSuccess(), "empty native group failed");
            ErrorIs(AsyncCommandContext::BorrowNative(context, grants[0], 0, 8, CommandAccessMode::Read), "access.range_delegated");
            Require(AsyncCommandContext::Join(context, empty.Value()).IsSuccess(), "empty group did not explicitly close");
            Require(AsyncCommandContext::BorrowNative(context, grants[0], 0, 8, CommandAccessMode::Write).IsSuccess(), "empty close did not restore parent range");
            return CommandResult::Success();
        });
    auto compiled = f.CompileTasks(package); probe->Runtime = compiled->TaskGroups();
    ActiveExecutionSet execution; execution.PlanGeneration = 82; execution.Partitions = {compiled};
    const auto result = f.Execution.Execute(execution, {});
    if (result.Failed) for (const auto& issue : result.Issues) std::cerr << issue.Result.Code() << ':' << issue.Result.Message() << '\n';
    Require(result.Failed == 0 && probe->Valid && probe->Drops == 1 && (*f.Data)[0] == 1234, "native Task delegation transaction failed");
}

void TestNativeQueuedTaskClosure(unsigned closure) {
    NativeFixture f;
    auto first = std::make_shared<NativeTaskProbe>(), second = std::make_shared<NativeTaskProbe>();
    first->HoldInvoke = true;
    second->HoldInvoke = closure == 4;
    struct Guard { std::shared_ptr<NativeTaskProbe> Probe; ~Guard() { Probe->Release(false); } } guard{first};
    AsyncTaskGroupHandle group;
    auto package = f.Package({{f.Backing, AccessMode::Read}}, [&](CommandRunContext& context, const NativeGrants& grants) {
        const std::vector<HostNativeGrantUse> uses{{grants[0], CommandAccessMode::Read}};
        auto begun = AsyncCommandContext::BeginNativeTaskGroup(context, uses);
        Require(begun.IsSuccess(), "queued closure Begin failed"); group = begun.Value();
        const auto submit = [&](const std::shared_ptr<NativeTaskProbe>& probe) {
            auto caller = std::make_unique<NativeTaskPayload>(NativeTaskPayload{probe, grants[0], CommandAccessMode::Read});
            AsyncTaskRequest work; work.Payload = {caller.get(), &NativeTaskPayload::Drop, sizeof(NativeTaskPayload)};
            work.OwnedInvoke = &NativeTaskPayload::Invoke; work.NativeAccess = uses;
            auto result = AsyncCommandContext::Submit(context, group, work);
            Require(result.IsSuccess(), "queued read Task Submit failed"); static_cast<void>(caller.release()); return result.Value();
        };
        const auto running = submit(first);
        NativeUntil([&] { return first->Started.load() == 1; }, "first read Task did not hold single permit");
        const auto queued = submit(second);
        if (closure == 4) NativeUntil([&] { return second->Started.load() == 1; }, "sibling read Tasks did not share native range");
        else Require(second->Started == 0, "queued Task bypassed single execution permit");
        AsyncQuiesceToken prepared;
        if (closure == 0) Require(first->Runtime->Cancel(group).IsSuccess(), "queued group Cancel failed");
        if (closure == 1 || closure == 3) {
            auto result = first->Runtime->PrepareQuiesce(f.Consumer, MakeStaticAsyncScopeIdentity(f.Consumer));
            Require(result.IsSuccess(), "queued group Prepare failed"); prepared = result.Value();
            if (closure == 3) Require(first->Runtime->CommitQuiesce(prepared).IsSuccess(), "queued group Commit failed");
        }
        if (closure == 2) Require(f.Worlds.Accesses()->Revoke(f.Provider, f.Backing).IsSuccess(), "native Revoke failed");
        if (closure != 0 && closure != 4) Require(!AsyncCommandContext::BeginNativeTaskGroup(context, uses), "closed native admission accepted new group");
        if (closure == 4) {
            auto sibling = AsyncCommandContext::BeginNativeTaskGroup(context, uses);
            Require(sibling && AsyncCommandContext::Join(context, sibling.Value()), "sibling read group did not share native range");
        }
        auto rejected = std::make_unique<NativeTaskPayload>(NativeTaskPayload{second, grants[0], CommandAccessMode::Read});
        AsyncTaskRequest rejectedWork;
        rejectedWork.Payload = {rejected.get(), &NativeTaskPayload::Drop, sizeof(NativeTaskPayload)};
        rejectedWork.OwnedInvoke = &NativeTaskPayload::Invoke; rejectedWork.NativeAccess = uses;
        if (closure != 4) Require(!AsyncCommandContext::Submit(context, group, rejectedWork), "closed group accepted another Task");
        first->Release(false);
        second->Release(false);
        auto joined = AsyncCommandContext::Join(context, group);
        if (closure == 0 || closure == 3) ErrorIs(joined, "async.task_group_cancelled");
        else Require(joined.IsSuccess(), "already-admitted queued Task lost rights after Prepare/Revoke");
        for (auto task : {running, queued}) {
            auto reclaimed = AsyncCommandContext::ReclaimNativePayload(context, task);
            Require(reclaimed.IsSuccess(), "closed task payload did not become reclaimable");
            reclaimed.Value().Payload.Drop(reclaimed.Value().Payload.Object);
        }
        if (closure == 1) Require(first->Runtime->AbortQuiesce(prepared).IsSuccess(), "queued Prepare Abort failed");
        return CommandResult::Success();
    });
    auto compiled = f.CompileTasks(package, closure == 4 ? 2 : 1);
    first->Runtime = second->Runtime = compiled->TaskGroups();
    ActiveExecutionSet execution; execution.PlanGeneration = 83; execution.Partitions = {compiled};
    const auto report = f.Execution.Execute(execution, {});
    const bool cancelled = closure == 0 || closure == 3;
    if (report.CoreFatal || report.Failed) {
        std::cerr << "queued closure=" << closure << " core_fatal=" << report.CoreFatal
            << " failed=" << report.Failed << " executed=" << report.Executed << '\n';
        for (const auto& issue : report.Issues)
            std::cerr << issue.Result.Code() << ':' << issue.Result.Message() << '\n';
    }
    // Join already reports cancellation above. Handling that result completes
    // the explicit wait; a joined terminal group only leaves cleanup ownership.
    Require(!report.CoreFatal && report.Failed == 0, "handled queued Join changed the parent Command result");
    Require(first->Valid && second->Valid && first->Drops == 1 && second->Drops == 1 &&
        second->Started == (cancelled ? 0u : 1u), "queued cancel/in-flight rights/payload ownership mismatch");
    static_cast<void>(first->Runtime->PumpRetirement());
}

void TestNativeNestedTask(bool abandonEmpty) {
    NativeFixture f;
    auto probe = std::make_shared<NativeTaskProbe>(); probe->AbandonEmpty = abandonEmpty;
    AsyncTaskGroupHandle rootHandle;
    auto package = f.Package({{f.Backing, AccessMode::Write}}, [&](CommandRunContext& context, const NativeGrants& grants) {
        const std::vector<HostNativeGrantUse> uses{{grants[0], CommandAccessMode::Write}};
        auto root = AsyncCommandContext::BeginNativeTaskGroup(context, uses);
        Require(root.IsSuccess(), "nested native root failed");
        rootHandle = root.Value();
        auto caller = std::make_unique<NativeTaskPayload>(NativeTaskPayload{probe, grants[0], CommandAccessMode::Write});
        AsyncTaskRequest parent;
        parent.Payload = {caller.get(), &NativeTaskPayload::Drop, sizeof(NativeTaskPayload)}; parent.NativeAccess = uses;
        parent.OwnedInvoke = [](void* value, const AsyncTaskContext& taskContext) noexcept {
            auto& payload = *static_cast<NativeTaskPayload*>(value); auto state = payload.Probe;
            try {
                auto before = state->Runtime->BorrowNative(taskContext, payload.Grant, 0, 8, CommandAccessMode::Write);
                Require(before.IsSuccess(), "nested parent Task borrow failed");
                AsyncTaskGroupRequest childRequest; childRequest.ParentGroup = taskContext.Self.Group;
                childRequest.NativeAccess = {{payload.Grant, CommandAccessMode::Write}};
                ErrorIs(state->Runtime->BeginTaskGroup(childRequest), "access.borrow_busy");
                Require(state->Runtime->ReleaseNative(taskContext, before.Value().Token).IsSuccess(), "nested parent release failed");
                auto child = state->Runtime->BeginTaskGroup(childRequest);
                Require(child.IsSuccess(), "nested Task group failed");
                ErrorIs(state->Runtime->BorrowNative(taskContext, payload.Grant, 0, 8, CommandAccessMode::Read), "access.range_delegated");
                auto leaf = std::make_unique<NativeTaskPayload>(NativeTaskPayload{state, payload.Grant, CommandAccessMode::Write});
                AsyncTaskRequest work;
                work.Payload = {leaf.get(), &NativeTaskPayload::Drop, sizeof(NativeTaskPayload)};
                work.OwnedInvoke = &NativeTaskPayload::Invoke; work.NativeAccess = childRequest.NativeAccess;
                auto submitted = state->Runtime->Submit(child.Value(), work);
                Require(submitted.IsSuccess(), "nested leaf Submit failed"); static_cast<void>(leaf.release());
                Require(state->Runtime->Join(child.Value()).IsSuccess(), "nested single-permit helping failed");
                ErrorIs(state->Runtime->ReleaseNative(taskContext, state->Prior), "access.borrow_stale");
                auto after = state->Runtime->BorrowNative(taskContext, payload.Grant, 0, 8, CommandAccessMode::Write);
                Require(after.IsSuccess(), "nested Join did not restore actual parent Task authority");
                auto recovered = state->Runtime->ReclaimPayload(submitted.Value(), {0, taskContext.Self});
                Require(recovered.IsSuccess(), "nested payload Reclaim failed");
                recovered.Value().Payload.Drop(recovered.Value().Payload.Object);
                Require(state->Runtime->ReleaseTaskGroup(child.Value()).IsSuccess(), "nested group did not retire child-first");
                Require(state->Runtime->ReleaseNative(taskContext, after.Value().Token).IsSuccess(), "nested restored batch release failed");
                if (state->AbandonEmpty) Require(state->Runtime->BeginTaskGroup(childRequest).IsSuccess(), "abandoned empty native child failed");
                return AsyncTaskOutcome::Succeeded;
            } catch (const std::exception& e) { std::cerr << e.what() << '\n'; state->Valid = false; return AsyncTaskOutcome::Failed; }
        };
        auto submitted = AsyncCommandContext::Submit(context, root.Value(), parent);
        Require(submitted.IsSuccess(), "nested parent Submit failed"); static_cast<void>(caller.release());
        auto joined = AsyncCommandContext::Join(context, root.Value());
        if (abandonEmpty) ErrorIs(joined, "async.task_group_failed");
        else Require(joined.IsSuccess(), "nested Command Join failed");
        auto recovered = AsyncCommandContext::ReclaimNativePayload(context, submitted.Value());
        Require(recovered.IsSuccess(), "nested parent payload Reclaim failed");
        recovered.Value().Payload.Drop(recovered.Value().Payload.Object);
        return CommandResult::Success();
    });
    auto compiled = f.CompileTasks(package, 1); probe->Runtime = compiled->TaskGroups();
    ActiveExecutionSet execution; execution.PlanGeneration = 84; execution.Partitions = {compiled};
    const auto report = f.Execution.Execute(execution, {});
    if (!abandonEmpty && report.Failed) for (const auto& issue : report.Issues) std::cerr << issue.Result.Message() << '\n';
    Require((abandonEmpty ? report.Failed == 1 : report.Failed == 0) && probe->Valid && probe->Drops == 2 && (*f.Data)[0] == 1234,
        "native nested delegation/permit/payload chain failed");
    NativeUntil([&] { static_cast<void>(probe->Runtime->PumpRetirement()); return !probe->Runtime->Query(rootHandle); }, "native nested group retirement did not converge");
}

void TestNativeGroupUseCapacity() {
    NativeFixture f;
    auto package = f.Package({{f.Backing, AccessMode::Read}}, [](CommandRunContext&, const NativeGrants&) { return CommandResult::Success(); });
    const auto set = package.HostAccessGrants().front();
    auto slot = HostNativeCommandInvocation::Create(set);
    Require(slot && slot.Value()->Claim(set->Command(), f.Consumer, set->Scope(), 71, 72, 73, 74), "native group capacity admission failed");
    auto claim = slot.Value()->ClaimOwner();
    std::array<HostNativeUseToken, 256> uses;
    for (auto& use : uses) { auto held = claim->RetainPhysicalUse(); Require(held.IsSuccess(), "native group capacity setup failed"); use = held.Value(); }
    AsyncTaskGroupRuntime arena(98011);
    AsyncTaskGroupRequest request;
    request.Owner = f.Consumer; request.World = set->Scope(); request.ParentCommand = set->Command();
    request.CodeLifetime = package.Nodes.front().Command.Instance;
    request.ExecutionSet = 71; request.PlanGeneration = 72; request.Partition = 73; request.OriginEpoch = 74;
    request.Grant = f.TaskGrant(); request.CommandInvocation = claim->Identity(); request.StructuredPayloads = true;
    request.NativeClaim = claim; request.NativeAccess = {{set->Entries()[0].Grant, CommandAccessMode::Read}};
    const auto before = f.Ledger->Snapshot().Global.ChargedBytes;
    ErrorIs(arena.BeginTaskGroup(request), "access.use_capacity");
    const auto refused = arena.Snapshot();
    Require(refused.Groups.empty() && refused.BudgetBytes == 0 && refused.CleanupShellReservations == 0 &&
        f.Ledger->Snapshot().Global.ChargedBytes == before, "native use capacity refusal retained group, cleanup slot or budget");
    Require(claim->ReleasePhysicalUse(uses[0]).IsSuccess(), "native use capacity refund failed");
    auto group = arena.BeginTaskGroup(request);
    Require(group && arena.Join(group.Value()) && arena.ReleaseTaskGroup(group.Value()), "native capacity retry/empty settlement failed");
    for (std::size_t i = 1; i < uses.size(); ++i) Require(claim->ReleasePhysicalUse(uses[i]).IsSuccess(), "native capacity cleanup failed");
    slot.Value()->Finish();
    Require(f.Ledger->Snapshot().Global.ChargedBytes == before, "native group capacity retry retained budget");
}

void TestNativeClosureOrder(unsigned closure, bool beforeClaim) {
    NativeFixture f;
    unsigned runs = 0;
    auto close = [&] {
        if (closure == 0) Require(f.Worlds.Accesses()->Revoke(f.Provider, f.Backing).IsSuccess(), "native revoke failed");
        else if (closure == 1) f.Session->Prepare();
        else f.Session->Retire();
    };
    auto package = f.Package({{f.Backing, AccessMode::Write}}, [&](CommandRunContext& context, const NativeGrants& grants) {
        ++runs;
        if (!beforeClaim) {
            // A different thread must be able to close admission while Invoke
            // is on the stack: the original gate cannot span business code.
            std::thread closer(close); closer.join();
        }
        auto write = AsyncCommandContext::BorrowNative(context, grants[0], 0, 32, CommandAccessMode::Write);
        Require(write && write.Value().WriteData, "admitted native authority was retroactively revoked");
        reinterpret_cast<std::uint64_t*>(write.Value().WriteData)[0] = 77;
        Require(AsyncCommandContext::ReleaseNative(context, write.Value().Token).IsSuccess(), "closed provider refused cleanup");
        auto again = AsyncCommandContext::BorrowNative(context, grants[0], 0, 8, CommandAccessMode::Read);
        Require(again && *reinterpret_cast<const std::uint64_t*>(again.Value().ReadData) == 77,
            "fixed range could not be borrowed again after close");
        return CommandResult::Success();
    });
    auto graph = f.Compile(package);
    if (beforeClaim) close();
    auto report = f.Execution.Execute(graph, {});
    if (beforeClaim) NativeRejected(report, "access.invocation_closed");
    else Require(report.Executed == 1 && !report.Failed && (*f.Data)[0] == 77, "claim-first native data did not complete");
    NativeRejected(f.Execution.Execute(graph, {}), "access.invocation_closed");
    Require(runs == (beforeClaim ? 0u : 1u) && (*f.Data)[0] == (beforeClaim ? 10u : 77u), "closed native callback ran");
    if (closure == 1 && beforeClaim) {
        f.Session->Abort();
        Require(f.Execution.Execute(graph, {}).Executed == 1, "Abort did not restore native new claims");
        Require(f.Worlds.Accesses()->Revoke(f.Provider, f.Backing).IsSuccess(), "native explicit revoke failed");
        f.Session->Prepare(); f.Session->Abort();
        NativeRejected(f.Execution.Execute(graph, {}), "access.invocation_closed");
    }
}

void TestNativePhysicalClaims() {
    NativeFixture f;
    Executor otherExecutor;
    auto independentData = std::make_shared<std::array<std::uint64_t, 8>>();
    auto independent = f.Register(independentData);
    auto alias = f.Worlds.Accesses()->Alias(f.Provider, f.Backing, 16, 16);
    Require(alias.IsSuccess(), "native physical alias failed");
    unsigned nextRuns = 0, independentRuns = 0;
    auto writer = [&](CommandRunContext& context, const NativeGrants& grants) {
        ++nextRuns;
        auto view = AsyncCommandContext::BorrowNative(context, grants.back(), 0, 8, CommandAccessMode::Write);
        Require(view.IsSuccess(), "second graph physical write failed");
        *reinterpret_cast<std::uint64_t*>(view.Value().WriteData) = 99;
        return CommandResult::Success();
    };
    auto next = f.Compile(f.Package({{independent, AccessMode::Write}, {alias.Value(), AccessMode::Write}}, writer));
    auto structure = f.Compile(f.Package({{f.Backing, AccessMode::StructureWrite}}, writer));
    auto disjoint = f.Compile(f.Package({{f.Backing, AccessMode::Write, 1}}, writer));
    auto freeRoot = f.Compile(f.Package({{independent, AccessMode::Write}}, [&](CommandRunContext&, const NativeGrants&) {
        ++independentRuns; return CommandResult::Success();
    }));
    auto first = f.Compile(f.Package({{f.Backing, AccessMode::Write}}, [&](CommandRunContext& context, const NativeGrants& grants) {
        auto view = AsyncCommandContext::BorrowNative(context, grants[0], 0, 8, CommandAccessMode::Write);
        Require(view.IsSuccess(), "first graph write failed");
        *reinterpret_cast<std::uint64_t*>(view.Value().WriteData) = 88;
        Require(AsyncCommandContext::ReleaseNative(context, view.Value().Token).IsSuccess(), "first release failed");
        // Releasing a batch does not finish this invocation's physical use.
        // A second top-level driver observes the first callback's retained use.
        // Command callbacks cannot synchronously reenter Executor on their stack.
        std::exception_ptr failure;
        std::thread concurrent([&] {
            try {
                NativeRejected(otherExecutor.Execute(next, {}), "access.physical_busy");
                NativeRejected(otherExecutor.Execute(structure, {}), "access.physical_busy");
                Require(otherExecutor.Execute(freeRoot, {}).Executed == 1, "multi-root refusal leaked the first root claim");
                Require(otherExecutor.Execute(disjoint, {}).Executed == 1, "disjoint native partition was globally serialized");
            } catch (...) { failure = std::current_exception(); }
        });
        concurrent.join();
        if (failure) std::rethrow_exception(failure);
        return CommandResult::Success();
    }));
    auto report = f.Execution.Execute(first, {});
    Require(report.Executed == 1 && !report.Failed && !report.CoreFatal && nextRuns == 1 && independentRuns == 1,
        "old/new physical conflict proof failed");
    Require(otherExecutor.Execute(next, {}).Executed == 1 && nextRuns == 2 && (*f.Data)[2] == 99,
        "Finish did not release original root for next plan");
    Require(otherExecutor.Execute(structure, {}).Executed == 1 && nextRuns == 3 && (*f.Data)[0] == 99,
        "StructureWrite remained blocked after all users exited");
    // Exceptions use the same original invocation destructor/Finish path.
    auto throwing = f.Compile(f.Package({{f.Backing, AccessMode::Write}}, [](CommandRunContext& context, const NativeGrants& grants) -> CommandResult {
        Require(AsyncCommandContext::BorrowNative(context, grants[0], 0, 8, CommandAccessMode::Write).IsSuccess(), "throwing borrow failed");
        throw std::runtime_error("native controlled callback failure");
    }));
    const auto thrown = f.Execution.Execute(throwing, {});
    Require(thrown.Failed == 1 && thrown.Issues.size() == 1 &&
        thrown.Issues[0].Result.Code() == "executor.command_exception", "callback exception did not follow existing policy");
    Require(otherExecutor.Execute(next, {}).Executed == 1, "exception Finish leaked native physical ownership");
}

void TestNativeConcurrentGraphs() {
    NativeFixture f;
    Executor other;
    std::mutex mutex;
    std::condition_variable changed;
    bool entered = false, leave = false;
    unsigned readerRuns = 0, writerRuns = 0;
    auto secondRead = f.Compile(f.Package({{f.Backing, AccessMode::Read}}, [&](CommandRunContext& context, const NativeGrants& grants) {
        auto view = AsyncCommandContext::BorrowNative(context, grants[0], 0, 32, CommandAccessMode::Read);
        Require(view && *reinterpret_cast<const std::uint64_t*>(view.Value().ReadData) == 10, "shared read data changed");
        ++readerRuns; return CommandResult::Success();
    }));
    auto write = f.Compile(f.Package({{f.Backing, AccessMode::Write}}, [&](CommandRunContext& context, const NativeGrants& grants) {
        auto view = AsyncCommandContext::BorrowNative(context, grants[0], 0, 32, CommandAccessMode::Write);
        Require(view.IsSuccess(), "concurrent writer borrow failed");
        *reinterpret_cast<std::uint64_t*>(view.Value().WriteData) = 66;
        ++writerRuns; return CommandResult::Success();
    }));
    auto first = f.Compile(f.Package({{f.Backing, AccessMode::Read}}, [&](CommandRunContext& context, const NativeGrants& grants) {
        auto view = AsyncCommandContext::BorrowNative(context, grants[0], 0, 32, CommandAccessMode::Read);
        Require(view.IsSuccess(), "first concurrent read failed");
        std::unique_lock lock(mutex); entered = true; changed.notify_all();
        Require(changed.wait_for(lock, std::chrono::seconds(5), [&] { return leave; }), "concurrent fixture release timed out");
        Require(*reinterpret_cast<const std::uint64_t*>(view.Value().ReadData) == 10, "conflicting graph mutated live reader storage");
        return CommandResult::Success();
    }));
    ExecutionReport firstResult;
    std::thread running([&] { firstResult = f.Execution.Execute(first, {}); });
    // Always release/join before asserting, including a failed observation.
    bool observed;
    { std::unique_lock lock(mutex); observed = changed.wait_for(lock, std::chrono::seconds(3), [&] { return entered; }); }
    ExecutionReport readResult, writeResult, sameGraph;
    if (observed) {
        readResult = other.Execute(secondRead, {});
        writeResult = other.Execute(write, {});
        sameGraph = other.Execute(first, {});
    }
    { std::scoped_lock lock(mutex); leave = true; changed.notify_all(); }
    running.join();
    Require(observed && firstResult.Executed == 1 && !firstResult.Failed, "concurrent first graph failed");
    Require(readResult.Executed == 1 && readerRuns == 1, "compatible readers were serialized");
    NativeRejected(writeResult, "access.physical_busy");
    Require(sameGraph.ConcurrentOperationRejected && sameGraph.Executed == 0, "compiled slot concurrent-use guard was bypassed");
    Require(other.Execute(write, {}).Executed == 1 && writerRuns == 1 && (*f.Data)[0] == 66,
        "cross-thread reader Finish did not restore write admission");
}

void TestGrantBindRejection() {
    auto created = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    Require(created.IsSuccess(), "rejection budget failed");
    std::shared_ptr<BudgetLedger> ledger = std::move(created.Value());
    EventLog events; WorldManager worlds(events);
    Require(worlds.BindHostAccessRegistry(914, ledger).IsSuccess(), "rejection directory failed");
    const ModuleGenerationOwner provider{{41, 1}, 1}, consumer{{42, 1}, 1};
    Require(worlds.InstallStaticModuleBinding(consumer).IsSuccess(), "rejection consumer failed");
    auto storage = std::make_shared<std::array<std::uint64_t, 4>>();
    const std::array<AccessRange, 1> ranges{{{0, 32}}};
    NativeAccessBacking descriptor{provider, MakeStaticAsyncScopeIdentity(provider), storage->data(), 32, 8, 1,
        ranges, std::make_shared<int>(1), storage,
        [](const void*, const AccessConsumer&, std::uint32_t) -> std::uint32_t { return 1; }};
    auto backing = worlds.Accesses()->RegisterNative(descriptor);
    Require(backing.IsSuccess(), "rejection backing failed");
    std::size_t binds = 0, runs = 0;
    SchedulerSystemHost host("Grant.OutsideClosure", consumer);
    Require(host.Connect(worlds.GetStaticSystemHost()).IsSuccess(), "rejection connect failed");
    {
        auto update = host.BeginUpdate();
        Require(update.Bind<GrantCommand>({.Name = "Grant.Rejected"}, GrantCommand{worlds.Accesses(), backing.Value(),
            MakeStaticAsyncScopeIdentity(consumer), &binds, &runs}) && update.Commit(), "rejection command failed");
    }
    auto rejected = worlds.BuildRuntimePlanSnapshot(1, ledger.get());
    Require(!rejected && binds == 1, "provider outside actual Host closure was self-authorized");
    Require(worlds.InstallStaticModuleBinding(provider).IsSuccess(), "rejection provider install failed");
    SchedulerSystemHost promote("Grant.Promote", consumer);
    HostBuildContext context;
    const std::array providers{provider, consumer};
    Require(context.SetCapabilityProviderScope(providers).IsSuccess(), "promotion closure failed");
    Require(promote.Connect(worlds.GetStaticSystemHost()).IsSuccess(), "promotion connect failed");
    {
        auto update = promote.BeginUpdate();
        Require(update.Bind<GrantCommand>({.Name = "Grant.Promote"}, GrantCommand{worlds.Accesses(), backing.Value(),
            MakeStaticAsyncScopeIdentity(consumer), &binds, &runs, true}) && update.Commit(), "promotion command failed");
    }
    ErrorIs(worlds.GetStaticSystemHost().BuildPlanChild(promote, context), "access.unproven_declaration");
}
}
int main(int argc, char** argv) {
    if (argc == 2 && std::strcmp(argv[1], "--grant-storage-budget") == 0) {
        try { TestAccessGrantStorageBudget(); return 0; }
        catch (const std::exception& error) {
            AccessRejectAfter = -1; TraceAccessStorage = false;
            budget_ledger_test::SetRetirementHook(nullptr);
            std::cerr << error.what() << '\n'; return 1;
        }
    }
    if (argc == 2 && std::strcmp(argv[1], "--backing-storage-budget") == 0) {
        try { TestAccessBackingStorageBudget(); return 0; }
        catch (const std::exception& error) {
            AccessRejectAfter = -1; TraceAccessStorage = false;
            world_test::AccessStorageAccess::SetNativeStoragePreparedHook(nullptr);
            budget_ledger_test::SetRetirementHook(nullptr);
            std::cerr << error.what() << '\n'; return 1;
        }
    }
    if (argc == 2 && std::strcmp(argv[1], "--directory-storage-budget") == 0) {
        try { TestAccessDirectoryStorageBudget(); return 0; }
        catch (const std::exception& error) {
            AccessRejectAfter = -1; TraceAccessStorage = false;
            budget_ledger_test::SetRetirementHook(nullptr);
            std::cerr << error.what() << '\n'; return 1;
        }
    }
    TestHostAdmissionLockSet();
    try {
        if (argc == 2 && std::strcmp(argv[1], "--provider-static-exit") == 0) {
            PrepareProviderStaticExit();
            return 0;
        }
        TestProviderContextRoutes();
        TestProviderCTable();
        TestObjectProviderQueryWindow();
        TestStaticUninstallPreservesWorldCommand();
        TestActualCommandBindBridge();
        TestLauncherProviderBind();
        TestPublicAccessRunAdapter(AccessMode::Write); TestPublicAccessRunAdapter(AccessMode::StructureWrite);
        TestNativeInvocationData(); TestRetainedNativeClaimOwner(); TestRetainedNativeWriter();
        TestNativePhysicalClaims(); TestNativeConcurrentGraphs();
        for (bool nested : {false, true}) {
            TestNativeTaskLifetime(CommandAccessMode::Read, nested); TestNativeTaskLifetime(CommandAccessMode::Write, nested);
        }
        TestNativeTaskDelegation();
        for (unsigned closure = 0; closure < 3; ++closure) {
            TestCaptureWaitsForNativeExit(CommandAccessMode::Read, closure);
            TestCaptureWaitsForNativeExit(CommandAccessMode::Write, closure);
        }
        for (unsigned closure = 0; closure < 5; ++closure) TestNativeQueuedTaskClosure(closure);
        TestNativeNestedTask(false); TestNativeNestedTask(true);
        TestNativeGroupUseCapacity();
        for (unsigned closure = 0; closure < 3; ++closure) {
            TestNativeClosureOrder(closure, true); TestNativeClosureOrder(closure, false);
        }
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
    try { TestCanonicalBacking(); TestNoSessionHostClosure(); TestInvalidAndReentrantPolicy(); TestPartitionLimitAndRetainedLifetime(); TestHostDirectoryOwner(); TestObjectSessionTransactions(); TestSystemAndLauncherSessions(); TestPlanOwnerBudget(); TestCompiledGrantSnapshots(); TestGrantBindRejection(); TestGrantRelatedPublications(); TestDetachedPublicationOwner();
        for (const auto scenario : {GrantPublicationCase::RevokeBefore, GrantPublicationCase::PrepareBefore,
            GrantPublicationCase::RetireBefore, GrantPublicationCase::GenerationBefore, GrantPublicationCase::Success,
            GrantPublicationCase::RevokeInsideClaim, GrantPublicationCase::RevokeAfterClaim, GrantPublicationCase::OwnerFailure,
            GrantPublicationCase::Cancel, GrantPublicationCase::MissingGate, GrantPublicationCase::ForeignGate})
            TestGrantPublicationRejection(scenario);
    }
    catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
