#include <WorldManager/control/WorldCAbiCommandPrivate.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldManager.hpp>
#include <ModuleManager/include/Support/tye/module/RuntimeModuleExport.hpp>
#include <common/include/coreOnly/tye/common/EventLog.hpp>
#include <common/include/coreOnly/tye/common/BudgetLedger.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldManagerTestHooks.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <iostream>
#include <new>
#include <limits>
#include <stdexcept>
#include <thread>
#if defined(_MSC_VER)
#include <malloc.h>
#endif

// Observe allocations without inducing a terminal failure if the noexcept
// implementation regresses. Assertions and diagnostics run outside this window.
static thread_local bool CountAllocations = false;
static thread_local std::size_t Allocations = 0;
static thread_local std::ptrdiff_t RejectAfter = -1;
static thread_local bool RejectedAllocation = false;
struct TracedCapabilityAllocation { void* Address = nullptr; std::size_t Size = 0; };
static thread_local std::array<TracedCapabilityAllocation, 256> CapabilityAllocations{};
static thread_local bool TraceCapabilityAllocations = false, CapabilityTraceOverflow = false;
static const void* WatchedCapabilityNode = nullptr;
static bool CapabilityNodeFreed = false, CapabilityRefundAfterFree = false;
static const tye::BudgetLedger* CapabilityLedger = nullptr;
static std::uint64_t CapabilityBudgetId = 0;
static unsigned CapabilityRefunds = 0, CapabilityNodeObservations = 0, CapabilityEarlyRefunds = 0;
void FreeObservedCapability(void* value, bool aligned = false) noexcept {
    if (TraceCapabilityAllocations)
        for (auto& allocation : CapabilityAllocations)
            if (allocation.Address == value) allocation = {};
    const bool watched = value && value == WatchedCapabilityNode;
#if defined(_MSC_VER)
    if (aligned) _aligned_free(value); else std::free(value);
#else
    static_cast<void>(aligned); std::free(value);
#endif
    if (watched) { CapabilityNodeFreed = true; WatchedCapabilityNode = nullptr; }
}
void RejectOneAllocation() {
    if (RejectAfter == 0) {
        RejectAfter = -1;
        RejectedAllocation = true;
        throw std::bad_alloc{};
    }
    if (RejectAfter > 0) --RejectAfter;
}
void* operator new(std::size_t size) {
    if (CountAllocations) ++Allocations;
    RejectOneAllocation();
    if (void* value = std::malloc(std::max<std::size_t>(size, 1))) {
        if (TraceCapabilityAllocations) {
            bool recorded = false;
            for (auto& allocation : CapabilityAllocations)
                if (!allocation.Address) { allocation = {value, size}; recorded = true; break; }
            if (!recorded) CapabilityTraceOverflow = true;
        }
        return value;
    }
    throw std::bad_alloc{};
}
void* operator new[](std::size_t size) { return ::operator new(size); }
void operator delete(void* value) noexcept { FreeObservedCapability(value); }
void operator delete[](void* value) noexcept { FreeObservedCapability(value); }
void operator delete(void* value, std::size_t) noexcept { FreeObservedCapability(value); }
void operator delete[](void* value, std::size_t) noexcept { FreeObservedCapability(value); }
void* operator new(std::size_t size, std::align_val_t alignment) {
    if (CountAllocations) ++Allocations;
    RejectOneAllocation();
#if defined(_MSC_VER)
    if (void* value = _aligned_malloc(std::max<std::size_t>(size, 1),
            static_cast<std::size_t>(alignment))) return value;
#else
    void* value = nullptr;
    if (posix_memalign(&value, static_cast<std::size_t>(alignment),
            std::max<std::size_t>(size, 1)) == 0) return value;
#endif
    throw std::bad_alloc{};
}
void* operator new[](std::size_t size, std::align_val_t alignment) {
    return ::operator new(size, alignment);
}
void operator delete(void* value, std::align_val_t) noexcept {
    FreeObservedCapability(value, true);
}
void operator delete[](void* value, std::align_val_t alignment) noexcept { ::operator delete(value, alignment); }
void operator delete(void* value, std::size_t, std::align_val_t alignment) noexcept { ::operator delete(value, alignment); }
void operator delete[](void* value, std::size_t, std::align_val_t alignment) noexcept { ::operator delete(value, alignment); }

using namespace tye;
namespace {
void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

void TestScopeProviderExhaustion() {
    EventLog events;
    WorldManager original(events);
    auto world = original.CreateWorld("original-scope", ValidationMode::Safe);
    Require(bool(world), "Could not create the original Scope identity");
    const auto oldScope = original.ScopeOf(world.Value());
    constexpr auto maximum = std::numeric_limits<std::uint64_t>::max();
    Require(world_test::SeedNextScopeProviderIdentityForTesting(maximum),
        "Could not advance the original Scope provider counter");
    WorldManager last(events);
    Require(last.ScopeProvider().Provider == maximum && last.ScopeProvider().IsValid(),
        "The final Scope provider identity was not issued exactly once");
    const auto finalWorld = last.CreateWorld("final-scope", ValidationMode::Safe);
    Require(finalWorld && last.ScopeOf(finalWorld.Value()).IsValid() &&
            last.ScopeProvider().Query(last.ScopeProvider().Context, last.ScopeOf(finalWorld.Value())) == SchedulerScopeState::Runnable,
        "The final valid Scope provider could not create and query its own World");
    WorldManager exhausted(events);
    WorldManager next(events);
    const auto afterZero = next.ScopeProvider();
    if (afterZero.Provider) {
        auto revivedWorld = next.CreateWorld("revived-scope", ValidationMode::Safe);
        const bool revived = revivedWorld && next.ScopeOf(revivedWorld.Value()) == oldScope &&
            afterZero.Query(afterZero.Context, oldScope) == SchedulerScopeState::Runnable;
        std::cout << "scope_provider_after_exhaustion=" << afterZero.Provider
                  << " old_scope_revived=" << revived << '\n';
    }
    Require(!exhausted.ScopeProvider().IsValid() && !afterZero.IsValid() && afterZero.Provider == 0,
        "Scope provider exhaustion wrapped and revived an earlier namespace");
    Require(!world_test::SeedNextScopeProviderIdentityForTesting(maximum) &&
            !world_test::SeedNextScopeProviderIdentityForTesting(0),
        "The Scope exhaustion probe reopened or reset an exhausted owner counter");
    const auto rejected = exhausted.CreateWorld("exhausted-scope", ValidationMode::Safe);
    Require(!rejected && rejected.GetError().Code() == "world.scope_provider_exhausted" &&
            exhausted.DiagnosticSnapshot().Worlds.empty(),
        "An exhausted Scope provider published a partial World");
    WorldManager later(events);
    Require(!later.ScopeProvider().IsValid() && later.ScopeProvider().Provider == 0 &&
            original.ScopeProvider().Query(original.ScopeProvider().Context, oldScope) == SchedulerScopeState::Runnable,
        "Scope exhaustion did not remain sticky or changed a live earlier World");
}

void TestWorldCreationAllocationRollback(bool staged) {
    unsigned refused = 0;
    bool exhausted = false;
    for (std::ptrdiff_t allocation = 0; allocation != 64; ++allocation) {
        EventLog events;
        WorldManager worlds(events);
        auto original = worlds.CreateWorld("original", ValidationMode::Safe);
        Require(original.IsSuccess(), "Original World creation failed");
        const auto scope = worlds.ScopeOf(original.Value());
        const auto revision = worlds.GetStaticSystemHost().Revision();
        const auto children = worlds.GetStaticSystemHost().PlanChildren().size();
        std::optional<Result<WorldHandle>> created;
        bool threw = false;
        RejectedAllocation = false;
        RejectAfter = allocation;
        try {
            created.emplace(staged
                ? worlds.CreateStagedWorld("candidate", ValidationMode::Safe)
                : worlds.CreateWorld("candidate", ValidationMode::Safe));
        } catch (const std::bad_alloc&) {
            threw = true;
        }
        RejectAfter = -1;
        const bool injected = RejectedAllocation;
        const bool failed = threw || (created && !*created);
        const auto live = worlds.GetActiveWorlds();
        if (failed) {
            ++refused;
            const bool restored = live.size() == 1 && live.front() == original.Value() &&
                worlds.GetStaticSystemHost().PlanChildren().size() == children &&
                worlds.GetStaticSystemHost().Revision() == revision &&
                worlds.IsActive(original.Value()) && worlds.ScopeOf(original.Value()) == scope;
            if (!restored) std::cerr << "World creation rollback: staged=" << staged
                << " allocation=" << allocation << " live=" << live.size()
                << " children=" << worlds.GetStaticSystemHost().PlanChildren().size() << '\n';
            Require(restored, "Failed World creation retained a slot or changed the original topology");
        } else {
            Require(created && created->IsSuccess() && live.size() == (staged ? 1u : 2u) &&
                worlds.GetStaticSystemHost().PlanChildren().size() == children + 1,
                "Successful World creation must publish exactly one connected root");
            const auto* value = worlds.Get(created->Value());
            Require(value && value->RootSystemHost &&
                value->RootSystemHost->Context().GetWorld() == created->Value() &&
                value->ActivationStaged == staged &&
                value->State == (staged ? WorldState::Paused : WorldState::Running),
                "Created World context or staged initial state mismatch");
        }
        if (!injected) { exhausted = true; break; }
    }
    Require(exhausted && refused != 0, "World creation allocation coverage did not reach its successful boundary");
    std::cout << "World creation single-allocation rollback: staged=" << staged
              << " refused=" << refused << " complete=1\n";
}

struct TypedCreationProbe final {
    static constexpr const char* TyeStableTypeName = "test.world.typed_creation";
    unsigned& Constructed;
    unsigned& Destroyed;
    TypedCreationProbe(unsigned& constructed, unsigned& destroyed)
        : Constructed(constructed), Destroyed(destroyed) { ++Constructed; }
    ~TypedCreationProbe() { ++Destroyed; }
};

struct TypedSystemCreationProbe final : ISystemHostProvider {
    static constexpr const char* TyeStableTypeName = "test.world.typed_system_creation";
    WorldCommandSystemHost Host{"typed", ModuleHandle{}};
    unsigned& Destroyed;
    TypedSystemCreationProbe(unsigned& constructed, unsigned& destroyed)
        : Destroyed(destroyed) { ++constructed; }
    ~TypedSystemCreationProbe() override { ++Destroyed; }
    ISystemHost& GetSystemHost() noexcept override { return Host; }
};

void TestTypedContextCreationAllocationRollback(unsigned mode) {
    unsigned refused = 0;
    bool exhausted = false;
    for (std::ptrdiff_t allocation = 0; allocation != 64; ++allocation) {
        EventLog events;
        unsigned constructed = 0, destroyed = 0, borrowedConstructed = 0, borrowedDestroyed = 0;
        TypedCreationProbe borrowed(borrowedConstructed, borrowedDestroyed);
        WorldManager worlds(events);
        auto original = worlds.CreateWorld("original", ValidationMode::Safe);
        Require(original.IsSuccess(), "Typed context World creation failed");
        const ModuleGenerationOwner owner{{17, 1}, 3};
        const auto rootRevision = worlds.GetStaticSystemHost().Revision();
        const auto bindingRevision = worlds.Get(original.Value())->BindingRevision;
        const auto codeRevision = worlds.Get(original.Value())->CodeRevision;
        std::optional<Result<void>> created;
        bool threw = false;
        RejectedAllocation = false;
        RejectAfter = allocation;
        try {
            if (mode == 0) created.emplace(worlds.AttachLocalControl<TypedCreationProbe>(
                original.Value(), owner, constructed, destroyed));
            if (mode == 1) created.emplace(worlds.AttachStaticControl<TypedCreationProbe>(
                owner, constructed, destroyed));
            if (mode == 2) created.emplace(worlds.AttachExistingStaticControl(owner, borrowed));
            if (mode == 3) created.emplace(worlds.AttachLocalSystem<TypedSystemCreationProbe>(
                original.Value(), owner, constructed, destroyed));
        } catch (const std::bad_alloc&) { threw = true; }
        RejectAfter = -1;
        const bool injected = RejectedAllocation;
        const bool failed = threw || (created && !*created);
        const bool present = mode == 0 ? worlds.GetLocal<TypedCreationProbe>(original.Value()) != nullptr :
            mode == 3 ? worlds.GetLocalSystem<TypedSystemCreationProbe>(original.Value()) != nullptr :
            worlds.GetStatic<TypedCreationProbe>() != nullptr;
        if (failed) {
            ++refused;
            const bool restored = !present && worlds.Get(original.Value())->InstalledModules.empty() &&
                !worlds.HasStaticModuleBinding(owner) && destroyed == constructed && borrowedDestroyed == 0 &&
                worlds.Get(original.Value())->BindingRevision == bindingRevision &&
                worlds.Get(original.Value())->CodeRevision == codeRevision &&
                worlds.GetStaticSystemHost().Revision() == rootRevision;
            if (!restored) std::cerr << "Typed context rollback: mode=" << mode
                << " allocation=" << allocation << " present=" << present
                << " constructed=" << constructed << " destroyed=" << destroyed << '\n';
            Require(restored, "Failed typed context creation changed the original object/binding/topology");
        } else Require(created && created->IsSuccess() && present && borrowedDestroyed == 0,
            "Successful typed context creation lost its actual owner");
        if (!injected) { exhausted = true; break; }
    }
    Require(exhausted && refused != 0, "Typed context allocation coverage did not reach its successful boundary");
    std::cout << "Typed context single-allocation rollback: mode=" << mode
              << " refused=" << refused << " complete=1\n";
}

struct Probe final {
    unsigned& Destroyed;
    void (*OnDestroy)(void*) = nullptr;
    void* Context = nullptr;
    Probe(unsigned& destroyed, void (*onDestroy)(void*), void* context)
        : Destroyed(destroyed), OnDestroy(onDestroy), Context(context) {}
    ~Probe() {
        ++Destroyed;
        if (OnDestroy != nullptr) OnDestroy(Context);
    }
};

std::shared_ptr<CAbiObjectLifetimeCell> MakeCell(unsigned& destroyed,
    void (*onDestroy)(void*) = nullptr, void* context = nullptr) {
    return std::make_shared<CAbiObjectLifetimeCell>(
        std::make_shared<Probe>(destroyed, onDestroy, context));
}

void ReleaseWithoutAllocation(ModuleGenerationOwner owner, WorldHandle world = {}) {
    Allocations = 0;
    CountAllocations = true;
    ReleaseCAbiObjectLifetimeCells(owner, world);
    CountAllocations = false;
    Require(Allocations == 0, "Retirement must transfer original nodes without allocating");
}

void TestIsolationAndBorrow() {
    const ModuleGenerationOwner owner{{40, 1}, 3};
    const ModuleGenerationOwner nextGeneration{{40, 1}, 4};
    const ModuleGenerationOwner reusedModuleSlot{{40, 2}, 3};
    const ModuleGenerationOwner otherModule{{41, 1}, 3};
    const WorldHandle a{10, 1}, b{11, 1}, reusedWorldSlot{10, 2};
    const std::array owners{owner, owner, owner, owner,
        nextGeneration, reusedModuleSlot, otherModule};
    const std::array worlds{a, b, WorldHandle{}, reusedWorldSlot, a, a, a};
    std::array<unsigned, 7> destroyed{};
    std::array<std::shared_ptr<CAbiObjectLifetimeCell>, 7> cells;
    for (std::size_t i = 0; i < cells.size(); ++i) {
        cells[i] = MakeCell(destroyed[i]);
        RegisterCAbiObjectLifetimeCell(owners[i], worlds[i], cells[i]);
    }
    RegisterCAbiObjectLifetimeCell(owner, a, cells[0]); // repeated weak registration
    RegisterCAbiObjectLifetimeCell(owner, a, nullptr);
    unsigned expiredDestroyed = 0;
    {
        auto expired = MakeCell(expiredDestroyed);
        RegisterCAbiObjectLifetimeCell(owner, a, expired);
    }
    Require(expiredDestroyed == 1, "Expired weak registrations must not pin objects");

    ReleaseWithoutAllocation({});
    ReleaseWithoutAllocation(owner, {99, 1});
    ReleaseWithoutAllocation(owner, a);
    Require(destroyed[0] == 1 && cells[0]->Acquire() == nullptr,
        "Exact World retirement must release and close its original cell");
    for (std::size_t i = 1; i < cells.size(); ++i) {
        Require(destroyed[i] == 0 && cells[i]->Acquire() != nullptr,
            "Exact retirement must preserve other Worlds, module slots and code generations");
    }
    ReleaseWithoutAllocation(owner, a);
    auto inFlight = cells[1]->Acquire();
    ReleaseWithoutAllocation(owner);
    Require(cells[1]->Acquire() == nullptr && destroyed[1] == 0 && inFlight != nullptr,
        "Retirement must close new acquisition while preserving the running callback borrow");
    Require(destroyed[2] == 1 && destroyed[3] == 1,
        "Owner retirement must include Static and all remaining exact World generations");
    inFlight.reset();
    Require(destroyed[1] == 1, "Last in-flight borrow must release the retired object");
    for (std::size_t i = 4; i < cells.size(); ++i) {
        Require(destroyed[i] == 0 && cells[i]->Acquire() != nullptr,
            "Owner wildcard must retain unrelated module generations");
        ReleaseWithoutAllocation(owners[i]);
        Require(destroyed[i] == 1 && cells[i]->Acquire() == nullptr,
            "Unrelated owner must remain independently releasable");
    }
    ReleaseWithoutAllocation(owner);
}

void TestExactObjectRetirementIsolation() {
    const ModuleGenerationOwner owner{{43, 1}, 3}, next{{43, 1}, 4};
    const WorldHandle world{13, 1};
    unsigned destroyed = 0, peerDestroyed = 0;
    auto selected = MakeCell(destroyed);
    auto object = selected->Acquire();
    auto duplicate = std::make_shared<CAbiObjectLifetimeCell>(object);
    auto peer = MakeCell(peerDestroyed);
    auto local = std::make_shared<CAbiObjectLifetimeCell>(object);
    auto generation = std::make_shared<CAbiObjectLifetimeCell>(object);
    RegisterCAbiObjectLifetimeCell(owner, {}, selected);
    RegisterCAbiObjectLifetimeCell(owner, {}, duplicate);
    RegisterCAbiObjectLifetimeCell(owner, {}, peer);
    RegisterCAbiObjectLifetimeCell(owner, world, local);
    RegisterCAbiObjectLifetimeCell(next, {}, generation);
    auto reusedAddress = std::shared_ptr<void>(object.get(), [](void*) {});
    auto alias = std::shared_ptr<void>(object, static_cast<std::byte*>(object.get()) + 1);
    ReleaseCAbiObjectLifetimeCells(owner, {}, reusedAddress);
    ReleaseCAbiObjectLifetimeCells(owner, {}, alias);
    Require(selected->Acquire() && duplicate->Acquire(),
        "An equal address or shared owner alone matched another object identity");
    reusedAddress.reset();
    alias.reset();
    Allocations = 0;
    CountAllocations = true;
    ReleaseCAbiObjectLifetimeCells(owner, {}, object);
    ReleaseCAbiObjectLifetimeCells(owner, {}, object);
    CountAllocations = false;
    Require(Allocations == 0 && !selected->Acquire() && !duplicate->Acquire() &&
        peer->Acquire() && local->Acquire() && generation->Acquire() && destroyed == 0,
        "Exact Static object retirement changed a peer, World, generation or in-flight borrow");
    ReleaseCAbiObjectLifetimeCells(owner, world, object);
    Require(!local->Acquire() && peer->Acquire() && generation->Acquire(),
        "Exact World object retirement changed another identity");
    ReleaseWithoutAllocation(owner);
    Require(peerDestroyed == 1 && generation->Acquire(), "Owner-wide retirement lost its original selection");
    ReleaseWithoutAllocation(next);
    Require(destroyed == 0, "Exact retirement destroyed the retained original object argument");
    object.reset();
    Require(destroyed == 1, "Last physical object borrow did not release exactly once");
}

void TestCellReleaseAllowsQueryDuringDestroy() {
    struct QueryProbe final {
        std::shared_ptr<CAbiObjectLifetimeCell> Cell;
        std::atomic<bool> Begin{false};
        std::atomic<bool> Returned{false};
        bool Empty = false;
        bool ReturnedDuringDestroy = false;
        static void Destroy(void* context) {
            auto& probe = *static_cast<QueryProbe*>(context);
            probe.Begin.store(true, std::memory_order_release);
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (!probe.Returned.load(std::memory_order_acquire) &&
                   std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
            probe.ReturnedDuringDestroy = probe.Returned.load(std::memory_order_acquire);
        }
    } probe;
    unsigned destroyed = 0;
    probe.Cell = MakeCell(destroyed, &QueryProbe::Destroy, &probe);
    const ModuleGenerationOwner owner{{72, 1}, 1};
    const WorldHandle world{22, 1};
    RegisterCAbiObjectLifetimeCell(owner, world, probe.Cell);
    std::thread query([&] {
        while (!probe.Begin.load(std::memory_order_acquire)) std::this_thread::yield();
        probe.Empty = probe.Cell->Acquire() == nullptr;
        probe.Returned.store(true, std::memory_order_release);
    });
    Allocations = 0;
    CountAllocations = true;
    ReleaseCAbiObjectLifetimeCells(owner, world);
    CountAllocations = false;
    query.join();
    Require(Allocations == 0, "Lifetime-cell release allocated while destroying the object");
    Require(destroyed == 1 && probe.ReturnedDuringDestroy && probe.Empty,
        "Object destruction held the lifetime-cell mutex and blocked a retirement query");
    probe.Cell->Release();
    Require(destroyed == 1 && probe.Cell->Acquire() == nullptr,
        "Repeated lifetime-cell release destroyed the object twice or reopened admission");
}

struct Reentry final {
    ModuleGenerationOwner Owner;
    ModuleGenerationOwner NestedOwner;
    WorldHandle World;
    std::shared_ptr<CAbiObjectLifetimeCell> Fresh;
    unsigned Calls = 0;

    static void Destroy(void* context) {
        auto& state = *static_cast<Reentry*>(context);
        ++state.Calls;
        ReleaseCAbiObjectLifetimeCells(state.NestedOwner);
        RegisterCAbiObjectLifetimeCell(state.Owner, state.World, state.Fresh);
    }
};

void TestReentry(bool exactWorld) {
    const ModuleGenerationOwner owner{{70, 1}, 1}, nestedOwner{{71, 1}, 1};
    const WorldHandle a{20, 1}, b{21, 1};
    unsigned triggerDestroyed = 0, peerDestroyed = 0, nestedDestroyed = 0, freshDestroyed = 0;
    Reentry reentry{owner, nestedOwner, a, MakeCell(freshDestroyed)};
    auto trigger = MakeCell(triggerDestroyed, &Reentry::Destroy, &reentry);
    auto peer = MakeCell(peerDestroyed);
    auto nested = MakeCell(nestedDestroyed);
    RegisterCAbiObjectLifetimeCell(owner, a, trigger);
    RegisterCAbiObjectLifetimeCell(owner, b, peer);
    RegisterCAbiObjectLifetimeCell(nestedOwner, b, nested);

    // The deleter intentionally registers a new cell and may allocate. It must
    // run outside the registry mutex, after the original matching set detaches.
    ReleaseCAbiObjectLifetimeCells(owner, exactWorld ? a : WorldHandle{});
    Require(triggerDestroyed == 1 && reentry.Calls == 1 && nestedDestroyed == 1,
        "Object deleters must be able to reenter retirement on a different owner");
    Require(peerDestroyed == (exactWorld ? 0u : 1u),
        "Reentrant release must preserve the original World selection");
    Require(freshDestroyed == 0 && reentry.Fresh->Acquire() != nullptr,
        "A registration made by a deleter belongs to the next release, not the detached set");
    ReleaseWithoutAllocation(owner);
    Require(freshDestroyed == 1 && peerDestroyed == 1,
        "The next release must retire reentrant registrations and remaining Worlds");
    ReleaseWithoutAllocation(nestedOwner);
}

struct ControlBlockCounts final {
    std::size_t Outstanding = 0;
};

template <class T> struct ObservedAllocator final {
    using value_type = T;
    ControlBlockCounts* Counts;
    explicit ObservedAllocator(ControlBlockCounts& counts) noexcept : Counts(&counts) {}
    template <class U> ObservedAllocator(const ObservedAllocator<U>& other) noexcept : Counts(other.Counts) {}
    T* allocate(std::size_t count) {
        auto* result = std::allocator<T>{}.allocate(count);
        Counts->Outstanding += count;
        return result;
    }
    void deallocate(T* value, std::size_t count) noexcept {
        Counts->Outstanding -= count;
        std::allocator<T>{}.deallocate(value, count);
    }
    template <class U> bool operator==(const ObservedAllocator<U>& other) const noexcept {
        return Counts == other.Counts;
    }
};

void TestExpiredRegistrationMaintenance() {
    EventLog events;
    WorldManager worlds(events);
    ControlBlockCounts counts;
    unsigned destroyed = 0;
    const ModuleGenerationOwner heldOwner{{82, 1}, 1};
    const WorldHandle heldWorld{31, 1};
    auto retainedSnapshot = std::allocate_shared<CAbiObjectLifetimeCell>(ObservedAllocator<CAbiObjectLifetimeCell>(counts),
        std::make_shared<Probe>(destroyed, nullptr, nullptr));
    RegisterCAbiObjectLifetimeCell(heldOwner, heldWorld, retainedSnapshot);
    constexpr std::size_t rounds = 32;
    std::array<ModuleGenerationOwner, rounds> owners;
    for (std::size_t i = 0; i < rounds; ++i) {
        // Repeated failed materialization/candidate generations have no later
        // committed-owner retirement to remove these weak registrations.
        owners[i] = {{81, 1}, i + 1};
        auto cell = std::allocate_shared<CAbiObjectLifetimeCell>(ObservedAllocator<CAbiObjectLifetimeCell>(counts),
            std::make_shared<Probe>(destroyed, nullptr, nullptr));
        RegisterCAbiObjectLifetimeCell(owners[i], i % 2 ? WorldHandle{30, 1} : WorldHandle{}, cell);
    }
    const bool valuesReleased = destroyed == rounds;
    Allocations = 0;
    CountAllocations = true;
    worlds.PumpLocationObjectRetirement();
    CountAllocations = false;
    const bool pumpDidNotAllocate = Allocations == 0;
    const auto afterExpiredPump = counts.Outstanding;
    const bool retainedAlive = retainedSnapshot->Acquire() != nullptr && destroyed == rounds;
    retainedSnapshot.reset();
    worlds.PumpLocationObjectRetirement();
    const auto afterLastSnapshotPump = counts.Outstanding;

    // Cleanup the unfixed case before reporting failure. Allocator state is
    // stack-owned and must outlive every control block even in a regression.
    for (const auto owner : owners) ReleaseCAbiObjectLifetimeCells(owner);
    ReleaseCAbiObjectLifetimeCells(heldOwner);
    Require(counts.Outstanding == 0, "Test cleanup must return every observed control block");
    Require(valuesReleased && retainedAlive && destroyed == rounds + 1,
        "Maintenance may discard only expired registrations, never a live snapshot's object");
    Require(pumpDidNotAllocate, "Existing management maintenance must not allocate for pruning");
    if (afterExpiredPump != 1 || afterLastSnapshotPump != 0) {
        std::cerr << "Expired registration blocks: after pump=" << afterExpiredPump
                  << " after last snapshot=" << afterLastSnapshotPump << '\n';
        throw std::runtime_error("Existing management pump retained expired Source/candidate cell control blocks");
    }
}

struct IdentityControlBlockState final {
    bool Armed = false;
    unsigned Calls = 0;
    ModuleGenerationOwner Other;
};
template<class T> struct IdentityControlBlockAllocator final {
    using value_type = T;
    std::shared_ptr<IdentityControlBlockState> Value;
    explicit IdentityControlBlockAllocator(std::shared_ptr<IdentityControlBlockState> value) : Value(std::move(value)) {}
    template<class U> IdentityControlBlockAllocator(const IdentityControlBlockAllocator<U>& other) : Value(other.Value) {}
    T* allocate(std::size_t count) { return std::allocator<T>{}.allocate(count); }
    void deallocate(T* object, std::size_t count) noexcept {
        auto state = Value;
        std::allocator<T>{}.deallocate(object, count);
        if (!state->Armed) return;
        state->Armed = false;
        ++state->Calls;
        ReleaseCAbiObjectLifetimeCells(state->Other);
    }
    template<class U> bool operator==(const IdentityControlBlockAllocator<U>& other) const noexcept {
        return Value == other.Value;
    }
};
void TestExpiredObjectIdentityReentry() {
    EventLog events;
    WorldManager worlds(events);
    const ModuleGenerationOwner owner{{84, 1}, 1}, other{{85, 1}, 1};
    auto state = std::make_shared<IdentityControlBlockState>();
    state->Other = other;
    unsigned otherDestroyed = 0;
    auto otherCell = MakeCell(otherDestroyed);
    RegisterCAbiObjectLifetimeCell(other, {}, otherCell);
    {
        auto object = std::shared_ptr<void>(new int(1), [](void* p) { delete static_cast<int*>(p); },
            IdentityControlBlockAllocator<int>(state));
        auto cell = std::make_shared<CAbiObjectLifetimeCell>(object);
        RegisterCAbiObjectLifetimeCell(owner, {}, cell);
    }
    // Only the registry's weak object identity retains this control block now.
    state->Armed = true;
    Allocations = 0;
    CountAllocations = true;
    worlds.PumpLocationObjectRetirement();
    CountAllocations = false;
    if (Allocations != 0 || state->Calls != 1 || otherDestroyed != 1)
        std::cerr << "Weak identity cleanup: allocations=" << Allocations << " calls=" << state->Calls
            << " peer_destroyed=" << otherDestroyed << " armed=" << state->Armed << '\n';
    Require(Allocations == 0 && state->Calls == 1 && otherDestroyed == 1,
        "Expired object identity released its last code owner under the registry lock");
}
void TestCommittedWorldDestroyRejectsLateCancel() {
    unsigned constructed = 0, destroyed = 0;
    bool retainedAfterCancel = false, retired = false;
    {
        EventLog events;
        WorldManager worlds(events);
        auto created = worlds.CreateWorld("late-cancel", ValidationMode::Safe);
        Require(created.IsSuccess(), "Late cancellation World creation failed");
        Require(worlds.AttachLocalControl<TypedCreationProbe>(created.Value(), ModuleHandle{},
                    constructed, destroyed).IsSuccess(), "Late cancellation object setup failed");
        Require(worlds.RequestPause(created.Value(), "test.pause", "Pause for destruction").IsSuccess(),
            "Late cancellation pause failed");
        worlds.FinalizePauses();
        auto candidate = worlds.PrepareDestroy(created.Value());
        Require(candidate.IsSuccess(), "Late cancellation destroy preparation failed");
        auto plan = worlds.BuildCandidatePlan(candidate.Value());
        Require(plan.IsSuccess() && worlds.Commit(candidate.Value()).IsSuccess(),
            "Late cancellation destroy commit failed");
        Require(!worlds.IsActive(created.Value()) && destroyed == 0,
            "Committed World must retain its object until retirement");
        worlds.Cancel(candidate.Value());
        retainedAfterCancel = destroyed == 0;
        retired = worlds.Retire(candidate.Value());
        std::cout << "Committed World late cancel: retained=" << retainedAfterCancel
                  << " retired=" << retired << " destroyed=" << destroyed << '\n';
        // Finish manager cleanup before reporting the old failed case.
    }
    Require(retainedAfterCancel && retired && constructed == 1 && destroyed == 1,
        "Late cancellation destroyed committed World storage before its retirement owner returned");
}
struct DirectRemovalCounters final {
    unsigned Prepared = 0, Committed = 0, Aborted = 0, Destroyed = 0;
    bool RejectSecondPrepare = true;
    bool RejectCommitOnce = false;
};
DirectRemovalCounters* ActiveDirectRemoval = nullptr;

ControlDescriptorSnapshot DirectRemovalDescriptor(TypeId type) {
    struct Value { DirectRemovalCounters* Counts; };
    ControlDescriptorSnapshot descriptor;
    descriptor.Type = type;
    descriptor.Name = "DirectRemovalProbe";
    descriptor.Construction = abi::ObjectConstructionKind::Default;
    descriptor.Size = sizeof(Value);
    descriptor.Alignment = alignof(Value);
    descriptor.ContractHash = 0x73164082;
    descriptor.Construct = [](void* storage, std::size_t, abi::ModuleError*) noexcept {
        new (storage) Value{ActiveDirectRemoval};
        return std::uint32_t{1};
    };
    descriptor.Destroy = [](void* storage) noexcept {
        auto* value = static_cast<Value*>(storage);
        ++value->Counts->Destroyed;
        value->~Value();
    };
    descriptor.PrepareQuiesce = [](void* storage, const abi::ObjectQuiesceContext*, abi::ModuleError* error) noexcept {
        auto& counts = *static_cast<Value*>(storage)->Counts;
        ++counts.Prepared;
        if (counts.RejectSecondPrepare && counts.Prepared == 2) {
            abi::SetModuleError(error, "test.direct_removal_prepare_rejected", "Second object rejected preparation.");
            return std::uint32_t{0};
        }
        return std::uint32_t{1};
    };
    descriptor.CommitQuiesce = [](void* storage, abi::QuiesceTransactionHandle, abi::ModuleError* error) noexcept {
        auto& counts = *static_cast<Value*>(storage)->Counts;
        ++counts.Committed;
        if (counts.RejectCommitOnce) {
            counts.RejectCommitOnce = false;
            abi::SetModuleError(error, "test.direct_removal_commit_blocked", "Retain the original Commit for retry.");
            return std::uint32_t{0};
        }
        return std::uint32_t{1};
    };
    descriptor.AbortQuiesce = [](void* storage, abi::QuiesceTransactionHandle, abi::ModuleError*) noexcept {
        ++static_cast<Value*>(storage)->Counts->Aborted;
        return std::uint32_t{1};
    };
    return descriptor;
}

void TestDirectModuleRemovalPreparesWholeScope() {
    DirectRemovalCounters counts;
    ActiveDirectRemoval = &counts;
    bool restored = false;
    {
        EventLog events;
        WorldManager worlds(events);
        const ModuleGenerationOwner owner{{93, 1}, 4};
        auto world = worlds.CreateWorld("removal", ValidationMode::Safe);
        Require(world.IsSuccess() && worlds.InstallModuleBinding(world.Value(), owner).IsSuccess(),
            "Direct removal binding fixture failed");
        const auto first = DirectRemovalDescriptor(MakeTypeId("test.direct_removal.first"));
        const auto second = DirectRemovalDescriptor(MakeTypeId("test.direct_removal.second"));
        const auto code = std::make_shared<int>(1);
        Require(worlds.AttachLocalControl(world.Value(), OpaqueControlRequest{owner, {}, first, code}).IsSuccess() &&
            worlds.AttachLocalControl(world.Value(), OpaqueControlRequest{owner, {}, second, code}).IsSuccess(),
            "Direct removal object fixture failed");
        const auto result = worlds.RemoveModuleFromWorldAtEpochBoundary(world.Value(), owner.Module);
        restored = !result && counts.Prepared == 2 && counts.Committed == 0 && counts.Aborted == 1 &&
            counts.Destroyed == 0 && worlds.HasModuleBinding(world.Value(), owner) &&
            worlds.HasLocal(world.Value(), first.Type) && worlds.HasLocal(world.Value(), second.Type);
        std::cout << "Direct module removal prepare rejection: prepared=" << counts.Prepared
                  << " committed=" << counts.Committed << " aborted=" << counts.Aborted
                  << " destroyed=" << counts.Destroyed << '\n';
    }
    ActiveDirectRemoval = nullptr;
    Require(restored && counts.Destroyed == 2,
        "Direct World module removal committed a prefix before another object rejected Prepare");
}

void TestDirectModuleRemovalRetryAndIsolation(bool hasBinding) {
    DirectRemovalCounters counts;
    counts.RejectSecondPrepare = false;
    counts.RejectCommitOnce = true;
    ActiveDirectRemoval = &counts;
    {
        EventLog events;
        WorldManager worlds(events);
        const ModuleGenerationOwner owner{{94, 1}, 5};
        auto world = worlds.CreateWorld("retry-removal", ValidationMode::Safe);
        auto peer = worlds.CreateWorld("preserved-peer", ValidationMode::Safe);
        Require(world && peer && worlds.InstallModuleBinding(peer.Value(), owner) &&
            worlds.InstallStaticModuleBinding(owner), "Direct removal peer bindings failed");
        if (hasBinding) Require(worlds.InstallModuleBinding(world.Value(), owner).IsSuccess(),
            "Direct removal target binding failed");
        auto first = DirectRemovalDescriptor(MakeTypeId("test.direct_removal.retry.first"));
        auto second = DirectRemovalDescriptor(MakeTypeId("test.direct_removal.retry.second"));
        auto sharedStatic = first;
        sharedStatic.Scope = abi::ObjectScope::Static;
        const auto code = std::make_shared<int>(2);
        Require(worlds.AttachLocalControl(world.Value(), OpaqueControlRequest{owner, {}, first, code}) &&
            worlds.AttachLocalControl(world.Value(), OpaqueControlRequest{owner, {}, second, code}) &&
            worlds.AttachLocalControl(peer.Value(), OpaqueControlRequest{owner, {}, first, code}) &&
            worlds.AttachStaticControl(OpaqueControlRequest{owner, {}, sharedStatic, code}),
            "Direct removal scope objects failed");
        auto blocked = worlds.RemoveModuleFromWorldAtEpochBoundary(world.Value(), owner.Module);
        Require(!blocked && counts.Prepared == 2 && counts.Committed == 2 && counts.Aborted == 0 &&
            counts.Destroyed == 0 && worlds.HasLocal(world.Value(), first.Type) &&
            worlds.HasLocal(world.Value(), second.Type), "Direct removal lost its blocked Commit owner");
        auto retried = worlds.RemoveModuleFromWorldAtEpochBoundary(world.Value(), owner.Module);
        Require(retried && retried.Value() == 2 && counts.Prepared == 2 && counts.Committed == 3 &&
            counts.Destroyed == 2 && !worlds.HasModuleBinding(world.Value(), owner.Module) &&
            worlds.HasModuleBinding(peer.Value(), owner) && worlds.HasStaticModuleBinding(owner) &&
            worlds.HasLocal(peer.Value(), first.Type) && worlds.HasStatic(first.Type),
            "Direct removal retry repeated Prepare, lost peer/Static storage or retained target objects");
        std::cout << "Direct module removal retry: bound=" << hasBinding
                  << " prepared=" << counts.Prepared << " committed=" << counts.Committed
                  << " destroyed=" << counts.Destroyed << " peers=2\n";
    }
    ActiveDirectRemoval = nullptr;
    Require(counts.Destroyed == 4, "Direct removal peer/Static final cleanup failed");
}
void TestDirectRemovalReleasesCommandCells() {
    DirectRemovalCounters counts;
    counts.RejectSecondPrepare = false;
    ActiveDirectRemoval = &counts;
    {
        EventLog events;
        WorldManager worlds(events);
        const ModuleGenerationOwner owner{{96, 1}, 3};
        auto world = worlds.CreateWorld("command-cell-shutdown", ValidationMode::Safe);
        auto peer = worlds.CreateWorld("command-cell-peer", ValidationMode::Safe);
        const auto descriptor = DirectRemovalDescriptor(MakeTypeId("test.shutdown.command_cell"));
        auto code = std::make_shared<int>(4);
        Require(world && peer && worlds.InstallModuleBinding(world.Value(), owner) &&
            worlds.InstallModuleBinding(peer.Value(), owner) &&
            worlds.AttachLocalControl(world.Value(), OpaqueControlRequest{owner, {}, descriptor, code}) &&
            worlds.AttachLocalControl(peer.Value(), OpaqueControlRequest{owner, {}, descriptor, code}),
            "Command-cell shutdown scope setup failed");
        auto target = std::make_shared<CAbiObjectLifetimeCell>(worlds.Get(world.Value())->Locals.at(descriptor.Type).Value);
        auto other = std::make_shared<CAbiObjectLifetimeCell>(worlds.Get(peer.Value())->Locals.at(descriptor.Type).Value);
        std::weak_ptr<void> weakObject = worlds.Get(world.Value())->Locals.at(descriptor.Type).Value;
        std::weak_ptr<const void> weakCode = code;
        code.reset();
        RegisterCAbiObjectLifetimeCell(owner, world.Value(), target);
        RegisterCAbiObjectLifetimeCell(owner, peer.Value(), other);
        Require(worlds.RequestPause(world.Value(), "test.pause", "Retire original objects").IsSuccess(),
            "Command-cell shutdown pause failed");
        worlds.FinalizePauses();
        const bool removed = worlds.RemoveModuleFromWorldAtEpochBoundary(world.Value(), owner.Module).IsSuccess();
        const bool exact = removed && !target->Acquire() && other->Acquire() && counts.Destroyed == 1;
        Require(worlds.RequestPause(peer.Value(), "test.pause", "Retire remaining peer").IsSuccess(),
            "Command-cell peer pause failed");
        worlds.FinalizePauses();
        Require(worlds.RemoveModuleFromWorldAtEpochBoundary(peer.Value(), owner.Module).IsSuccess(),
            "Command-cell peer shutdown failed");
        Require(exact && !other->Acquire() && counts.Destroyed == 2 && weakObject.expired() && weakCode.expired(),
            "Direct runtime shutdown retained command-owned objects or released another World's cells");
    }
    ActiveDirectRemoval = nullptr;
}

struct NativeFactoryDecline final {
    static constexpr const char* TyeStableTypeName = "test.native_factory.decline";
    static inline unsigned Attempts = 0;
    NativeFactoryDecline() {
        ++Attempts;
        throw std::runtime_error("Native constructor deliberately declined");
    }
};

void TestNativeFactoryRejectsIncompleteLifecycle() {
    for (unsigned route = 0; route != 4; ++route) {
        EventLog events;
        WorldManager worlds(events);
        auto world = worlds.CreateWorld("native-validation", ValidationMode::Safe);
        Require(world.IsSuccess(), "Native validation World creation failed");
        const ModuleGenerationOwner owner{{95, 1}, 1};
        const auto code = std::make_shared<int>(3);
        for (unsigned missing = 0; missing != 9; ++missing) {
            auto lifecycle = abi::MakeCAbiLifecycle<NativeFactoryDecline, false>();
            if (missing == 0) lifecycle.Bind = nullptr;
            if (missing == 1) lifecycle.PrepareQuiesce = nullptr;
            if (missing == 2) lifecycle.CommitQuiesce = nullptr;
            if (missing == 3) lifecycle.AbortQuiesce = nullptr;
            if (missing == 4) lifecycle.Capture = nullptr;
            if (missing == 5) lifecycle.Restore = nullptr;
            if (missing == 6) ++lifecycle.StructSize;
            if (missing == 8) {
                lifecycle.PrepareQuiesce = nullptr;
                lifecycle.CommitQuiesce = nullptr;
                lifecycle.AbortQuiesce = nullptr;
                lifecycle.Capture = nullptr;
                lifecycle.Restore = nullptr;
            }
            NativeFactoryDecline::Attempts = 0;
            Result<void> result = Result<void>::Success();
            if (route < 2) {
                ControlDescriptorSnapshot descriptor;
                descriptor.Type = MakeTypeId("test.native_factory.control");
                descriptor.Name = "NativeFactoryControl";
                descriptor.Size = sizeof(NativeFactoryDecline);
                descriptor.Alignment = alignof(std::max_align_t);
                descriptor.Scope = route == 0 ? abi::ObjectScope::World : abi::ObjectScope::Static;
                descriptor.CAbiLifecycle = lifecycle;
                OpaqueControlRequest request{owner, {}, descriptor, code};
                result = route == 0 ? worlds.AttachLocalControl(world.Value(), std::move(request)) :
                    worlds.AttachStaticControl(std::move(request));
            } else {
                SystemDescriptorSnapshot descriptor;
                descriptor.Type = MakeTypeId("test.native_factory.system");
                descriptor.Name = "NativeFactorySystem";
                descriptor.Size = sizeof(NativeFactoryDecline);
                descriptor.Alignment = alignof(std::max_align_t);
                descriptor.CAbiLifecycle = lifecycle;
                OpaqueSystemRequest request{owner, {}, descriptor, code};
                result = route == 2 ? worlds.AttachLocalSystem(world.Value(), std::move(request)) :
                    worlds.AttachStaticSystem(std::move(request));
            }
            if (missing != 0) {
                Require(!result && result.GetError().Code() != "world.invalid_opaque_descriptor" &&
                    NativeFactoryDecline::Attempts == 1,
                    "Native factory rejected a supported Host lifecycle subset or a complete table");
                continue;
            }
            if (NativeFactoryDecline::Attempts != 0) std::cout << "Incomplete native lifecycle: route=" << route
                << " missing=" << missing << " construct_attempts=" << NativeFactoryDecline::Attempts << '\n';
            Require(!result && result.GetError().Code() == "world.invalid_opaque_descriptor" &&
                NativeFactoryDecline::Attempts == 0,
                "Object factory entered Construct with an incomplete native lifecycle table");
        }
    }
    std::cout << "Native factory lifecycle validation: four routes/missing Bind rejected; Host subsets and complete table admitted\n";
}

struct DeclinedConstructionHost final {
    static constexpr TypeId Capability = MakeTypeId("test.declined_constructor.capability");
    static constexpr std::uint64_t Hash = 0x835912;
    std::shared_ptr<const void> Lifetime = std::make_shared<unsigned>(17);
    unsigned Value = 17, Attempts = 0, Destroys = 0;
    TyeAbiCapabilityHostApi Host{};
    TyeAbiOpaqueHandle Held{};
    bool Acquired = false;
    static TyeAbiCapabilityRequest Request() noexcept {
        TyeAbiCapabilityRequest request{};
        request.StructSize = sizeof(request);
        request.MinimumVersion = 1;
        request.InterfaceSize = sizeof(unsigned);
        request.Capability = Capability;
        request.ContractHash = Hash;
        return request;
    }
    static std::uint32_t TYE_ABI_CALL Construct(void* context, void*, std::uint64_t,
        const TyeAbiObjectHostContext* host, TyeAbiModuleError*) {
        auto& probe = *static_cast<DeclinedConstructionHost*>(context);
        ++probe.Attempts;
        probe.Host = host->Capabilities;
        const auto request = Request();
        TyeAbiModuleError error{};
        probe.Acquired = probe.Host.Acquire(probe.Host.Context, &request, &probe.Held,
            nullptr, nullptr, nullptr, nullptr, &error) != 0;
        return 0;
    }
    static void TYE_ABI_CALL Destroy(void* context, void*) {
        ++static_cast<DeclinedConstructionHost*>(context)->Destroys;
    }
};

void TestDeclinedConstructionRetiresHost() {
    for (unsigned route = 0; route != 4; ++route) {
        auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
        Require(bool(made), "Could not create the declined-construction budget");
        std::shared_ptr<BudgetLedger> budget = std::move(made).Value();
        {
            EventLog events;
            WorldManager worlds(events);
            Require(bool(worlds.BindHostAccessRegistry(9721, budget)), "Could not bind the construction Host ledger");
            DeclinedConstructionHost probe;
            CapabilityContext capabilities(CapabilityResolver{
                &probe,
                [](void* context, const CapabilityRequirement& request) {
                    auto& source = *static_cast<DeclinedConstructionHost*>(context);
                    return Result<CapabilityLeaseData>::Success({source.Lifetime, &source.Value,
                        {{96, 1}, 1}, 1, sizeof(unsigned), DeclinedConstructionHost::Hash,
                        MakeCapabilityContractRevision(request)});
                }, probe.Lifetime, nullptr});
            worlds.BindCapabilityContext(capabilities);
            auto world = worlds.CreateWorld("declined-construction", ValidationMode::Safe);
            Require(bool(world), "Could not create the declined-construction World");
            auto lifecycle = abi::MakeCAbiLifecycle<NativeFactoryDecline, false>();
            lifecycle.Context = &probe;
            lifecycle.Construct = &DeclinedConstructionHost::Construct;
            lifecycle.Destroy = &DeclinedConstructionHost::Destroy;
            const ModuleGenerationOwner owner{{95, 1}, 1};
            const auto code = std::make_shared<int>(3);
            Result<void> rejected = Result<void>::Success();
            if (route < 2) {
                ControlDescriptorSnapshot descriptor;
                descriptor.Type = MakeTypeId("test.declined_constructor.control");
                descriptor.Name = "DeclinedControl";
                descriptor.Size = sizeof(NativeFactoryDecline);
                descriptor.Alignment = alignof(std::max_align_t);
                descriptor.Scope = route == 0 ? abi::ObjectScope::World : abi::ObjectScope::Static;
                descriptor.CAbiLifecycle = lifecycle;
                OpaqueControlRequest request{owner, {}, descriptor, code};
                rejected = route == 0 ? worlds.AttachLocalControl(world.Value(), std::move(request)) :
                    worlds.AttachStaticControl(std::move(request));
            } else {
                SystemDescriptorSnapshot descriptor;
                descriptor.Type = MakeTypeId("test.declined_constructor.system");
                descriptor.Name = "DeclinedSystem";
                descriptor.Size = sizeof(NativeFactoryDecline);
                descriptor.Alignment = alignof(std::max_align_t);
                descriptor.CAbiLifecycle = lifecycle;
                OpaqueSystemRequest request{owner, {}, descriptor, code};
                rejected = route == 2 ? worlds.AttachLocalSystem(world.Value(), std::move(request)) :
                    worlds.AttachStaticSystem(std::move(request));
            }
            Require(!rejected && probe.Attempts == 1 && probe.Acquired && probe.Destroys == 0,
                "The declined constructor did not return its original failure with a retained credential");
            const auto request = DeclinedConstructionHost::Request();
            TyeAbiOpaqueHandle late{};
            TyeAbiModuleError error{};
            const auto acquiredLate = probe.Host.Acquire(probe.Host.Context, &request, &late,
                nullptr, nullptr, nullptr, nullptr, &error);
            const bool retired = !acquiredLate && std::string_view(error.Code) == "module.capability_host_retired";
            if (acquiredLate) probe.Host.Release(probe.Host.Context, late, &error);
            const bool released = probe.Host.Release(probe.Host.Context, probe.Held, &error) != 0;
            Require(retired && released && probe.Lifetime.use_count() == 2,
                "A failed constructor left its Object Host admitting new credentials or lost late Release");
        }
        const auto final = budget->Snapshot().Global;
        Require(final.ChargedBytes == 0 && final.ReservedBytes == 0,
            "Failed construction retained Object Host budget after its final credential returned");
    }
}

struct CapabilityNodeObject { static constexpr const char* TyeStableTypeName = "test.capability.node.object"; };
struct CapabilityNodeProbe {
    static constexpr TypeId Id = MakeTypeId("test.capability.node");
    static constexpr std::uint64_t Hash = 0x835919;
    static constexpr ModuleGenerationOwner Provider{{98, 1}, 1};
    std::shared_ptr<const void> Code = std::make_shared<unsigned>(19);
    std::shared_ptr<AccessProviderSession> Session;
    std::weak_ptr<const void> LastLease;
    TyeAbiObjectHostContext Host{};
    unsigned Mode = 0, Value = 19, Acquires = 0, Releases = 0, Destroys = 0;
    struct Lease {
        CapabilityNodeProbe* Probe = nullptr;
        std::shared_ptr<const void> Code;
        ~Lease() { if (Probe) ++Probe->Releases; }
    };
    static Result<CapabilityLeaseData> Acquire(void* context, const CapabilityRequirement& requirement) {
        auto& probe = *static_cast<CapabilityNodeProbe*>(context); ++probe.Acquires;
        auto lease = std::make_shared<Lease>(); lease->Probe = &probe; lease->Code = probe.Code;
        probe.LastLease = lease;
        if (probe.Mode == 2) probe.Session->Prepare();
        if (probe.Mode == 3) { RejectAfter = 0; RejectedAllocation = false; }
        return Result<CapabilityLeaseData>::Success({std::move(lease), &probe.Value, Provider,
            1, sizeof(unsigned), Hash, MakeCapabilityContractRevision(requirement)});
    }
    static Result<CapabilityLeaseData> Exact(void* context, const CapabilityRequirement& requirement,
        ModuleGenerationOwner owner) {
        if (owner != Provider) return Result<CapabilityLeaseData>::Failure("test.capability_owner", "Wrong provider.");
        return Acquire(context, requirement);
    }
    static std::uint32_t TYE_ABI_CALL Construct(void* context, void* storage, std::uint64_t,
        const TyeAbiObjectHostContext* host, TyeAbiModuleError*) {
        auto& probe = *static_cast<CapabilityNodeProbe*>(context);
        ::new (storage) CapabilityNodeObject{}; probe.Host = *host;
        probe.Session = world_test::AccessSessionFromHost(*host); return 1;
    }
    static void TYE_ABI_CALL Destroy(void* context, void* storage) {
        ++static_cast<CapabilityNodeProbe*>(context)->Destroys;
        static_cast<CapabilityNodeObject*>(storage)->~CapabilityNodeObject();
    }
};

bool CapabilityObservationInvalid = false, CapabilityNodePrepared = false;
void ObserveCapabilityRefund(const BudgetLedger* ledger, std::uint64_t id, BudgetReservationState) noexcept {
    if (ledger != CapabilityLedger || id != CapabilityBudgetId) return;
    CapabilityRefundAfterFree = CapabilityNodeFreed; ++CapabilityRefunds;
}
void ObservePreparedCapabilityNode(const void* record, std::uint64_t id) noexcept {
    if (CapabilityNodePrepared) { CapabilityObservationInvalid = true; return; }
    CapabilityNodePrepared = true;
    const auto address = reinterpret_cast<std::uintptr_t>(record);
    const void* allocation = nullptr;
    for (const auto& entry : CapabilityAllocations) {
        const auto start = reinterpret_cast<std::uintptr_t>(entry.Address);
        if (entry.Address && address >= start && address - start < entry.Size) {
            if (allocation) CapabilityObservationInvalid = true;
            allocation = entry.Address;
        }
    }
    if (!allocation || !id) CapabilityObservationInvalid = true;
    WatchedCapabilityNode = allocation; CapabilityBudgetId = id;
}

void TestCapabilityNodeStorageBudget() {
    for (unsigned mode = 0; mode != 4; ++mode) {
        auto made = BudgetLedger::Create(BudgetLedgerConfig::Defaults()); Require(bool(made), "Capability node ledger");
        std::shared_ptr<BudgetLedger> ledger = std::move(made).Value();
        {
            CapabilityNodeProbe probe;
            CapabilityContext capabilities(CapabilityResolver{&probe, &CapabilityNodeProbe::Acquire,
                probe.Code, &CapabilityNodeProbe::Exact});
            {
                EventLog events; WorldManager worlds(events);
                Require(bool(worlds.BindHostAccessRegistry(9741, ledger)), "Capability node Host ledger");
                worlds.BindCapabilityContext(capabilities);
                auto world = worlds.CreateWorld("Capability node storage", ValidationMode::Safe); Require(bool(world), "Capability node World");
                auto lifecycle = abi::MakeCAbiLifecycle<CapabilityNodeObject, false>();
                lifecycle.Context = &probe; lifecycle.Construct = &CapabilityNodeProbe::Construct;
                lifecycle.Destroy = &CapabilityNodeProbe::Destroy;
                lifecycle.Bind = [](void*, void*, const TyeAbiObjectHostContext*, TyeAbiModuleError*) -> std::uint32_t { return 1; };
                ControlDescriptorSnapshot descriptor;
                descriptor.Type = MakeTypeId("test.capability.node.control"); descriptor.Name = "CapabilityNode";
                descriptor.Size = sizeof(CapabilityNodeObject); descriptor.Alignment = alignof(std::max_align_t);
                descriptor.Scope = abi::ObjectScope::World; descriptor.CAbiLifecycle = lifecycle;
                Require(bool(worlds.AttachLocalControl(world.Value(), OpaqueControlRequest{{{97, 1}, 1}, {}, descriptor, probe.Code})),
                    "Capability node original object factory");
                Require(bool(probe.Session) && probe.Host.Capabilities.Acquire, "Capability node actual Object Host");
                const auto check = [&](unsigned operation) {
                    probe.Mode = operation;
                    const auto before = ledger->Snapshot().Global;
                    const auto released = probe.Releases;
                    CapabilityAllocations.fill({}); CapabilityTraceOverflow = false;
                    CapabilityObservationInvalid = false; CapabilityNodePrepared = false;
                    WatchedCapabilityNode = nullptr; CapabilityNodeFreed = false; CapabilityRefundAfterFree = false;
                    CapabilityBudgetId = 0; CapabilityRefunds = 0; CapabilityLedger = ledger.get();
                    world_test::SetCapabilityNodePreparedHook(&ObservePreparedCapabilityNode);
                    budget_ledger_test::SetRetirementHook(&ObserveCapabilityRefund);
                    TraceCapabilityAllocations = true;
                    auto request = DeclinedConstructionHost::Request();
                    request.Capability = CapabilityNodeProbe::Id; request.ContractHash = CapabilityNodeProbe::Hash;
                    TyeAbiOpaqueHandle handle{}; TyeAbiModuleError error{};
                    const void* interfaceValue = nullptr;
                    const auto& api = probe.Host.Capabilities;
                    const bool accepted = (operation == 1
                        ? api.AcquireForOwner(api.Context, &request, { {98, 1}, 1 }, &handle, &interfaceValue,
                            nullptr, nullptr, nullptr, &error)
                        : api.Acquire(api.Context, &request, &handle, &interfaceValue,
                            nullptr, nullptr, nullptr, &error)) != 0;
                    TraceCapabilityAllocations = false;
                    Require(!CapabilityTraceOverflow && !CapabilityObservationInvalid, "Capability node passive trace");
                    if (operation < 2) {
                        Require(accepted && interfaceValue == &probe.Value && !probe.LastLease.expired(), "Original native Capability lease");
                        if (operation == 1) {
                            BeginObjectHostRetire(*static_cast<CAbiObjectHostServices*>(probe.Host.Resources.Context));
                            TyeAbiOpaqueHandle denied{};
                            Require(!api.Acquire(api.Context, &request, &denied, nullptr, nullptr, nullptr, nullptr, &error), "Retired Host rejects new Capability");
                        }
                        Require(api.Release(api.Context, handle, &error) && !api.Release(api.Context, handle, &error), "Exact Capability release/stale rejection");
                    } else {
                        Require(!accepted && !handle.Provider && !interfaceValue && std::string_view(error.Code) ==
                            (operation == 2 ? "module.capability_host_retired" : "module.capability_acquire_failed"), "Original Capability preparation refusal");
                        if (operation == 3) Require(RejectedAllocation && RejectAfter == -1 && !CapabilityNodePrepared,
                            "Original node allocation failure was not reached");
                    }
                    world_test::SetCapabilityNodePreparedHook(nullptr);
                    budget_ledger_test::SetRetirementHook(nullptr);
                    if (CapabilityNodePrepared) {
                        Require(CapabilityNodeFreed && !WatchedCapabilityNode && CapabilityRefunds == 1, "Original Capability node/free/refund identity");
                        ++CapabilityNodeObservations; CapabilityEarlyRefunds += !CapabilityRefundAfterFree;
                    }
                    CapabilityLedger = nullptr; CapabilityBudgetId = 0;
                    const auto after = ledger->Snapshot().Global;
                    Require(probe.Releases == released + 1 && probe.LastLease.expired() &&
                        after.ChargedBytes == before.ChargedBytes && after.ReservedBytes == before.ReservedBytes,
                        "Original native Capability lease and exact node budget cleanup");
                };
                check(mode);
                if (mode == 2) probe.Session->Abort();
                if (mode >= 2) check(0);
            }
            probe.Session.reset();
            Require(probe.Destroys == 1, "Original Capability object destruction");
        }
        Require(!ledger->Snapshot().Global.ChargedBytes && !ledger->Snapshot().Global.ReservedBytes, "Capability node final refund");
    }
    std::cout << "capability_node observations=" << CapabilityNodeObservations << " early_refunds=" << CapabilityEarlyRefunds << '\n';
    Require(CapabilityNodeObservations == 5 && !CapabilityEarlyRefunds, "Capability budget refunded before its original tree node was freed");
}
void TestCandidateOutlivesManager() {
    auto events = std::make_unique<EventLog>();
    std::array<WorldChangeCandidate, 4> held;
    {
        auto worlds = std::make_unique<WorldManager>(*events);
        auto world = worlds->CreateWorld("candidate exit", ValidationMode::Debug);
        Require(world.IsSuccess(), "candidate exit World fixture failed");
        for (auto& candidate : held) {
            auto prepared = worlds->PrepareValidationMode(world.Value(), ValidationMode::Safe);
            Require(prepared.IsSuccess(), "candidate exit prepare failed");
            candidate = std::move(prepared).Value();
        }
        // Move/erase middle and head nodes before manager exit; shutdown must
        // find exactly the remaining original states without allocating.
        held[1] = std::move(held[3]);
        held[2] = {};
        CountAllocations = true; Allocations = 0;
        worlds.reset();
        CountAllocations = false;
        Require(Allocations == 0, "candidate invalidation allocated during manager shutdown");
    }
    for (auto& candidate : held) {
        Require(!candidate.IsValid(), "caller-held candidate remained valid after manager destruction");
        candidate = {}; // Formerly dereferenced the dead manager during cancellation.
    }
    DirectRemovalCounters counts; counts.RejectSecondPrepare = false;
    ActiveDirectRemoval = &counts;
    WorldChangeCandidate staged;
    {
        auto worlds = std::make_unique<WorldManager>(*events);
        auto world = worlds->CreateWorld("staged owner exit", ValidationMode::Debug);
        ModuleDescriptorSnapshot descriptor;
        descriptor.Id = "test.candidate.shutdown";
        descriptor.Controls.push_back(DirectRemovalDescriptor(MakeTypeId("test.candidate.shutdown.control")));
        auto prepared = worlds->PrepareInstall(world.Value(), {{71, 1}, 1}, {}, descriptor, std::make_shared<int>(1));
        Require(prepared.IsSuccess(), "staged candidate shutdown fixture failed");
        staged = std::move(prepared).Value();
        Require(counts.Destroyed == 0, "staged object was released before shutdown");
    }
    Require(counts.Destroyed == 1 && !staged.IsValid(), "manager exit did not cancel its original staged object");
    staged = {};
    Require(counts.Destroyed == 1, "late candidate destruction duplicated staged object cleanup");
    ActiveDirectRemoval = nullptr;
    // Reuse the same manager storage address: old candidates cannot route into
    // a new instance merely because its allocation happens to share an address.
    WorldChangeCandidate old;
    alignas(WorldManager) std::byte storage[sizeof(WorldManager)];
    auto* first = std::construct_at(reinterpret_cast<WorldManager*>(storage), *events);
    auto world = first->CreateWorld("first", ValidationMode::Debug);
    auto prepared = first->PrepareValidationMode(world.Value(), ValidationMode::Safe);
    Require(prepared.IsSuccess(), "same-address candidate prepare failed");
    old = std::move(prepared).Value();
    std::destroy_at(first);
    auto* second = std::construct_at(reinterpret_cast<WorldManager*>(storage), *events);
    auto next = second->CreateWorld("second", ValidationMode::Debug);
    old = {};
    Require(next && second->GetValidationMode(next.Value()) == ValidationMode::Debug,
            "old candidate modified a replacement manager at the same address");
    std::destroy_at(second);
}
} // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string_view(argv[1]) == "--capability-node-storage") {
            TestCapabilityNodeStorageBudget(); return EXIT_SUCCESS;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--scope-provider-exhaustion") {
            TestScopeProviderExhaustion();
            return EXIT_SUCCESS;
        }
        TestIsolationAndBorrow();
        TestExactObjectRetirementIsolation();
        TestCellReleaseAllowsQueryDuringDestroy();
        TestReentry(false);
        TestReentry(true);
        TestExpiredRegistrationMaintenance();
        TestExpiredObjectIdentityReentry();
        TestWorldCreationAllocationRollback(false);
        TestWorldCreationAllocationRollback(true);
        for (unsigned mode = 0; mode != 4; ++mode) TestTypedContextCreationAllocationRollback(mode);
        TestCommittedWorldDestroyRejectsLateCancel();
        TestDirectModuleRemovalPreparesWholeScope();
        TestDirectModuleRemovalRetryAndIsolation(true);
        TestDirectModuleRemovalRetryAndIsolation(false);
        TestDirectRemovalReleasesCommandCells();
        TestNativeFactoryRejectsIncompleteLifecycle();
        TestDeclinedConstructionRetiresHost();
        TestCandidateOutlivesManager();
        std::cout << "Object lifetime retirement: allocation-free, isolated, borrowed and reentrant\n";
        return EXIT_SUCCESS;
    } catch (const std::exception& error) {
        CountAllocations = false;
        RejectAfter = -1;
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
