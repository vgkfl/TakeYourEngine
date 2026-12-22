#include <WorldManager/include/coreOnly/tye/world/AccessRegistry.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldManagerTestHooks.hpp>
#include <common/include/coreOnly/tye/common/CheckedIdentity.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceLoadScope.hpp>
#include <Scheduler/include/Interface/tye/system/CommandContext.hpp>
#include <algorithm>
#include <atomic>
#include <limits>
#include <mutex>
#include <optional>
#include <type_traits>
#include <thread>
#include <vector>

namespace tye {
namespace {
std::atomic<world_test::AccessStorageAccess::NativeStorageHook> NativeStoragePreparedHook{nullptr};
Result<TyeResourceBorrowViewV1> ResourceBorrowMetadata(Result<abi::ResourcePayloadView> queried) {
    using Output = Result<TyeResourceBorrowViewV1>;
    if (!queried) return Output::Failure(queried.GetError());
    const auto& v = queried.Value();
    TyeResourceBorrowViewV1 out{}; out.StructSize = sizeof(out);
    out.Mode = static_cast<std::uint32_t>(v.Access);
    out.Resource = {v.Resource.Index, v.Resource.Generation}; out.StableType = v.Type;
    out.Owner = {{v.Owner.Module.Index, v.Owner.Module.Generation}, v.Owner.CodeGeneration};
    out.PayloadRevision = v.PayloadRevision; out.ReadData = v.Payload;
    out.WriteData = v.Access == abi::AccessMode::Write ? const_cast<void*>(v.Payload) : nullptr;
    out.ByteExtent = v.PayloadSize; out.PayloadAlignment = v.PayloadAlignment;
    return Output::Success(out);
}
}
struct AccessRegistry::Root final {
    static std::shared_ptr<Root> Create() {
        return std::shared_ptr<Root>(new Root{}, [](Root* value) noexcept {
            auto ledger = std::move(value->Ledger);
            auto code = std::move(value->CodeLifetime);
            auto session = std::move(value->Session);
            auto budget = std::move(value->Budget);
            delete value;
        });
    }
    std::shared_ptr<BudgetLedger> Ledger; // outlives reservation and independent storage
    BudgetReservation Budget;
    std::shared_ptr<const void> CodeLifetime; // storage owner released before code
    std::shared_ptr<const void> StorageOwner;
    std::shared_ptr<AccessProviderSession> Session;
    ModuleGenerationOwner Owner;
    AsyncScopeIdentity Scope;
    std::uintptr_t Address = 0;
    std::uint64_t Extent = 0, Alignment = 0, Layout = 0, Provider = 0, Identity = 0;
    std::array<AccessRange, 64> Partitions;
    std::size_t Count = 0;
    std::uint32_t (*Authorize)(const void*, const AccessConsumer&, std::uint32_t) = nullptr;
    std::atomic<bool> Revoked{false};
    CommandAccessKey ResourceKey;
    std::uint64_t ResourceRevision = 0;
    // Physical use belongs to this original native root, not a plan identity.
    // Protected by the Host publication gate. Aliases share these counters.
    std::array<std::uint64_t, 64> Readers{};
    std::uint64_t Writers = 0;
};
struct AccessRegistry::State final {
    struct Routes final {
        // Process-lifetime, non-owning infrastructure. Constant initialization
        // and trivial destruction avoid a mutex lifetime ending before a
        // namespace-static Host container populated later in main is destroyed.
        struct Lock final {
            std::atomic_flag Flag = ATOMIC_FLAG_INIT;
            void lock() noexcept {
                while (Flag.test_and_set(std::memory_order_acquire)) std::this_thread::yield();
            }
            void unlock() noexcept { Flag.clear(std::memory_order_release); }
        } Mutex;
        State* Head = nullptr;
        std::atomic<std::uint64_t> Next{1};
        std::uint64_t Issue() noexcept {
            auto value = Next.load(std::memory_order_relaxed);
            while (value) {
                auto next = value;
                AdvanceIdentity(next);
                if (Next.compare_exchange_weak(value, next, std::memory_order_relaxed)) return value;
            }
            return 0;
        }
    };
    static Routes& RouteOwner() {
        static_assert(std::is_trivially_destructible_v<Routes>);
        static constinit Routes routes;
        return routes;
    }
    static std::uint64_t CurrentThreadIdentity() noexcept {
        // OS thread ids may be recycled after thread exit. The same Host
        // identity owner issues this non-reusable, trivially retained TLS value.
        static thread_local const auto identity = RouteOwner().Issue();
        return identity;
    }
    struct View {
        std::shared_ptr<Root> Backing;
        AccessRange Range;
        bool Alias = false;
        std::shared_ptr<const ResourceAccessProof> ResourceProof;
        AsyncScopeIdentity ResourceScope;
    };
    struct Slot { std::uint32_t Generation = 1; std::optional<View> Value; };
    std::shared_ptr<BudgetLedger> Ledger;
    BudgetReservation Budget;
    std::uint64_t Provider = 0, NextIdentity = 1, RouteIdentity = 0;
    std::uint32_t NextGrant = 1;
    std::shared_ptr<HostAccessPublicationOwner> PublicationOwner;
    std::mutex Mutex;
    std::vector<Slot> Views;
    std::vector<std::weak_ptr<Root>> Roots;
    struct SessionSlot { std::uint64_t Identity = 0; std::weak_ptr<AccessProviderSession> Session; };
    std::vector<SessionSlot> Sessions;
    std::weak_ptr<State> Self;
    State* NextRoute = nullptr;
    bool Routed = false, Closed = false;
    void UnlinkRoute() noexcept {
        auto& routes = RouteOwner();
        std::lock_guard lock(routes.Mutex);
        if (!Routed) return;
        auto** link = &routes.Head;
        while (*link && *link != this) link = &(*link)->NextRoute;
        if (*link) *link = NextRoute;
        NextRoute = nullptr; Routed = false;
    }
    ~State() { UnlinkRoute(); }
    View* Find(AccessBackingHandle handle) noexcept {
        if (handle.Provider != Provider || !handle.IsValid() || handle.Index >= Views.size()) return nullptr;
        auto& slot = Views[handle.Index];
        return slot.Generation == handle.Generation && slot.Value ? &*slot.Value : nullptr;
    }
    Result<BudgetReservation> Reserve(std::size_t bytes) {
        return Ledger->Reserve({BudgetSubsystem::Graph, BudgetAdmissionCategory::Ordinary,
            BudgetValueKind::Estimated, bytes, Ledger->Config().GraphEstimateVersion,
            {CanonicalAccessDomain, Provider, 1}});
    }
    std::size_t FreeView() const noexcept {
        for (std::size_t i = 0; i < Views.size(); ++i)
            if (Views[i].Generation && !Views[i].Value) return i;
        return Views.size();
    }
};

world_test::AccessStorageAccess::Observation
world_test::AccessStorageAccess::Capture(const AccessRegistry& registry, bool publicationOwner) noexcept {
    if (!registry._state) return {};
    if (publicationOwner) {
        const auto& value = registry._state->PublicationOwner;
        return {value.get(), value->_budget.Id(), value};
    }
    return {registry._state.get(), registry._state->Budget.Id(), registry._state};
}
world_test::AccessStorageAccess::Observation
world_test::AccessStorageAccess::CaptureSession(const std::shared_ptr<AccessProviderSession>& session) noexcept {
    return session ? Observation{session.get(), session->_budget.Id(), session} : Observation{};
}
world_test::AccessStorageAccess::Observation
world_test::AccessStorageAccess::CaptureRoot(const AccessRegistry& registry, const AccessBackingHandle& handle) noexcept {
    if (!registry._state) return {};
    std::lock_guard lock(registry._state->Mutex);
    const auto* view = registry._state->Find(handle);
    return view ? Observation{view->Backing.get(), view->Backing->Budget.Id(), view->Backing} : Observation{};
}
void world_test::AccessStorageAccess::SetNativeStoragePreparedHook(NativeStorageHook hook) noexcept {
    NativeStoragePreparedHook.store(hook, std::memory_order_release);
}
world_test::AccessStorageAccess::Observation
world_test::AccessStorageAccess::CaptureGrant(const std::shared_ptr<const void>& owner) noexcept {
    const auto* grant = static_cast<const AccessRegistry::Grant*>(owner.get());
    return grant ? Observation{grant, grant->_budget.Id(), owner} : Observation{};
}
world_test::AccessStorageAccess::Observation
world_test::AccessStorageAccess::CaptureGrantSet(
    const std::shared_ptr<const HostCommandAccessGrantSet>& value, bool entries) noexcept {
    return value ? Observation{entries ? static_cast<const void*>(value->_entries.data()) : value.get(),
        value->_budget.Id(), value} : Observation{};
}

std::shared_ptr<BudgetLedger> AccessRegistry::BudgetOwner() const noexcept {
    return _state ? _state->Ledger : std::shared_ptr<BudgetLedger>{};
}

Result<void> AccessRegistry::CheckCaptureReady(const AccessProviderSession& session) {
    auto state = std::static_pointer_cast<State>(session._directory.lock());
    if (!state) return Result<void>::Failure("access.session_closed", "The original capture session directory has exited.");
    // Prepare closes new admission, so an empty selected Root stays empty
    // throughout this exact transaction's Capture. Batch strong references
    // outlive all locks: a final Root release can invoke external storage code.
    for (std::size_t start = 0; start < state->Roots.size(); start += 64) {
        std::array<std::shared_ptr<Root>, 64> retained;
        {
            PublicationVisibilityGuard visibility(session._publicationOwner->Gate(), std::try_to_lock);
            if (!visibility.OwnsLock())
                return Result<void>::Failure("access.physical_busy", "Capture physical-use evidence is busy; retry.");
            std::unique_lock sessionLock(session._mutex, std::try_to_lock);
            if (!sessionLock.owns_lock())
                return Result<void>::Failure("access.physical_busy", "Capture session evidence is busy; retry.");
            if (!session._prepared || session._retired || session._provider != state->Provider)
                return Result<void>::Failure("access.session_closed", "Capture requires the exact Prepared Object session.");
            std::unique_lock stateLock(state->Mutex, std::try_to_lock);
            if (!stateLock.owns_lock())
                return Result<void>::Failure("access.physical_busy", "Capture directory evidence is busy; retry.");
            if (state->Closed)
                return Result<void>::Failure("access.session_closed", "The original capture directory is closed.");
            const auto count = std::min(retained.size(), state->Roots.size() - start);
            for (std::size_t i = 0; i < count; ++i) retained[i] = state->Roots[start + i].lock();
            for (const auto& root : retained) {
                if (root && root->Session.get() == &session &&
                    (root->Writers || std::any_of(root->Readers.begin(), root->Readers.end(),
                        [](auto readers) { return readers != 0; })))
                    return Result<void>::Failure("access.physical_busy", "Selected Object native access must physically exit before Capture; retry.");
            }
        }
    }
    return Result<void>::Success();
}

Result<std::unique_ptr<AccessRegistry>> AccessRegistry::Create(
    std::uint64_t provider, std::shared_ptr<BudgetLedger> budget, std::size_t capacity) {
    // No dynamically initialized/destructed singleton: the route head/lock/
    // identity are fixed process storage; all owning nodes remain in State.
    auto& routes = State::RouteOwner();
    static_assert(sizeof(std::uintptr_t) == sizeof(std::uint64_t));
    if (!provider || !budget || !capacity || capacity > 65536)
        return Result<std::unique_ptr<AccessRegistry>>::Failure("access.capacity_invalid", "A bounded Host directory is required.");
    auto reserved = budget->Reserve({BudgetSubsystem::Graph, BudgetAdmissionCategory::Ordinary,
        BudgetValueKind::Estimated, sizeof(State) + capacity * (sizeof(State::Slot) +
            sizeof(std::weak_ptr<Root>) + sizeof(State::SessionSlot)),
        budget->Config().GraphEstimateVersion, {CanonicalAccessDomain, provider, 1}});
    if (!reserved) return Result<std::unique_ptr<AccessRegistry>>::Failure(reserved.GetError());
    try {
        auto state = std::shared_ptr<State>(new State{}, [](State* value) noexcept {
            auto ledger = std::move(value->Ledger);
            auto budget = std::move(value->Budget);
            delete value;
        });
        state->Budget = std::move(reserved).Value();
        state->Ledger = std::move(budget); state->Provider = provider;
        auto ownerBudget = state->Reserve(sizeof(HostAccessPublicationOwner));
        if (!ownerBudget) return Result<std::unique_ptr<AccessRegistry>>::Failure(ownerBudget.GetError());
        state->PublicationOwner = std::shared_ptr<HostAccessPublicationOwner>(
            new HostAccessPublicationOwner{}, [](HostAccessPublicationOwner* value) noexcept {
                auto ledger = std::move(value->_ledger);
                auto budget = std::move(value->_budget);
                delete value;
            });
        state->PublicationOwner->_ledger = state->Ledger;
        state->PublicationOwner->_budget = std::move(ownerBudget).Value();
        auto ownerCommitted = state->PublicationOwner->_budget.Commit();
        if (!ownerCommitted) return Result<std::unique_ptr<AccessRegistry>>::Failure(ownerCommitted.GetError());
        state->Views.resize(capacity); state->Roots.resize(capacity); state->Sessions.resize(capacity);
        state->Self = state;
        auto committed = state->Budget.Commit();
        if (!committed) return Result<std::unique_ptr<AccessRegistry>>::Failure(committed.GetError());
        auto registry = std::unique_ptr<AccessRegistry>(new AccessRegistry(state, Ownership::Host));
        {
            std::lock_guard lock(routes.Mutex);
            state->RouteIdentity = routes.Issue();
            if (state->RouteIdentity) {
                state->NextRoute = routes.Head; routes.Head = state.get(); state->Routed = true;
            }
        }
        if (!state->RouteIdentity)
            return Result<std::unique_ptr<AccessRegistry>>::Failure("access.session_identity_exhausted", "Provider route identity is exhausted.");
        return Result<std::unique_ptr<AccessRegistry>>::Success(std::move(registry));
    } catch (...) {
        return Result<std::unique_ptr<AccessRegistry>>::Failure("access.allocation_failed", "Directory preparation failed.");
    }
}
AccessRegistry::~AccessRegistry() {
    if (!_state || _ownership != Ownership::Host) return;
    DetachPublicationOwner();
    for (std::size_t i = 0; i < _state->Sessions.size(); ++i) {
        std::shared_ptr<AccessProviderSession> session;
        { std::lock_guard lock(_state->Mutex); session = _state->Sessions[i].Session.lock(); }
        if (session) session->Retire();
    }
}

Result<AccessRegistry> AccessRegistry::ResolveProvider(void* context) {
    using Output = Result<AccessRegistry>;
    const auto identity = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(context));
    if (!identity) return Output::Failure("access.session_closed", "A live Host-issued Provider context is required.");
    auto& routes = State::RouteOwner();
    std::uint64_t cursor = 0;
    bool first = true;
    for (;;) {
        // Declared outside the lock: the last State reference may unregister
        // its route. Never run that destruction while holding the route lock.
        std::shared_ptr<State> state;
        bool found = false;
        {
            std::lock_guard lock(routes.Mutex);
            for (auto* node = routes.Head; node; node = node->NextRoute) {
                if (!first && node->RouteIdentity >= cursor) continue;
                cursor = node->RouteIdentity; first = false; found = true;
                state = node->Self.lock();
                break;
            }
        }
        if (!found) break;
        if (!state) continue;
        std::shared_ptr<AccessProviderSession> session;
        {
            std::lock_guard lock(state->Mutex);
            if (!state->Closed) for (auto& slot : state->Sessions) {
                if (slot.Identity != identity) continue;
                session = slot.Session.lock();
                if (!session) slot = {};
                break;
            }
        }
        if (session) {
            AccessRegistry resolved(std::move(state), Ownership::View, std::move(session));
            if (!resolved.ProviderAvailable())
                return Output::Failure("access.session_closed", "The original Provider session is not available on this thread.");
            return Output::Success(std::move(resolved));
        }
    }
    return Output::Failure("access.session_closed", "The Provider context is no longer addressable.");
}

Result<AccessRegistry> AccessRegistry::CommandView(const AccessProviderSession& session) {
    using Output = Result<AccessRegistry>;
    auto state = std::static_pointer_cast<State>(session._directory.lock());
    if (!state) return Output::Failure("access.session_closed", "The original Host directory has exited.");
    std::scoped_lock sessionLock(session._mutex);
    std::scoped_lock stateLock(state->Mutex);
    if (session._retired || state->Closed || session._provider != state->Provider)
        return Output::Failure("access.session_closed", "The original Object directory is closed.");
    return Output::Success(AccessRegistry(std::move(state), Ownership::View));
}

bool AccessRegistry::ProviderAllowedLocked(bool preparation, bool cleanup) const noexcept {
    const auto& session = _providerSession;
    return session && !_state->Closed && !session->_retired &&
        session->_provider == _state->Provider && session->_ownerThread &&
        session->_ownerThread == State::CurrentThreadIdentity() &&
        session->ProviderGranted() &&
        (!session->_prepared || cleanup) && (!preparation || !session->_published);
}
bool AccessRegistry::CommandAvailable() const noexcept {
    if (!_state) return false;
    std::scoped_lock lock(_state->Mutex);
    return !_state->Closed;
}
bool AccessRegistry::ProviderAvailable() const noexcept {
    if (!_providerSession) return false;
    std::scoped_lock sessionLock(_providerSession->_mutex);
    std::scoped_lock stateLock(_state->Mutex);
    // Query may obtain a cleanup-only table while quiescing; every method checks
    // its own operation, so this cannot revive registration or revocation.
    return ProviderAllowedLocked(false, true);
}
Result<AccessBackingHandle> AccessRegistry::RegisterProviderNative(NativeAccessBacking descriptor) {
    if (!_providerSession)
        return Result<AccessBackingHandle>::Failure("access.session_closed", "A resolved original Provider session is required.");
    descriptor.Owner = _providerSession->_owner; descriptor.Scope = _providerSession->_scope;
    descriptor.Session = _providerSession; descriptor.CodeLifetime = _providerSession->_codeLifetime;
    return RegisterNative(descriptor);
}
Result<AccessBackingHandle> AccessRegistry::RegisterProviderNative(const TyeNativeBackingV1& descriptor) {
    using Output = Result<AccessBackingHandle>;
    if (descriptor.StructSize != sizeof(descriptor) || descriptor.IndependencePolicy != TYE_ACCESS_INDEPENDENT_ROOT ||
        descriptor.Flags || !descriptor.Partitions || !descriptor.PartitionCount || descriptor.PartitionCount > 64 ||
        !descriptor.StorageOwner || !descriptor.DropStorageOwner || !descriptor.Authorize)
        return Output::Failure("access.invalid_descriptor", "A complete independent native storage descriptor is required.");
    if (!ProviderAvailable()) return Output::Failure("access.session_closed", "The Provider session is not available.");
    struct Storage final {
        std::shared_ptr<BudgetLedger> Ledger;
        BudgetReservation Budget;
        void* Object = nullptr;
        void (TYE_ABI_CALL *Drop)(void*) = nullptr;
        std::uint32_t (TYE_ABI_CALL *Authorize)(const void*, const TyeAccessConsumerV1*, std::uint32_t) = nullptr;
        bool Adopted = false;
        ~Storage() { if (Adopted) { try { Drop(Object); } catch (...) {} } }
    };
    auto reserved = _state->Reserve(sizeof(Storage));
    if (!reserved) return Output::Failure(reserved.GetError());
    auto storage = std::shared_ptr<Storage>(new Storage{}, [](Storage* value) noexcept {
        auto ledger = std::move(value->Ledger);
        auto budget = std::move(value->Budget);
        delete value;
    });
    storage->Ledger = _state->Ledger; storage->Budget = std::move(reserved).Value();
    storage->Object = descriptor.StorageOwner; storage->Drop = descriptor.DropStorageOwner;
    storage->Authorize = descriptor.Authorize;
    auto committed = storage->Budget.Commit();
    if (!committed) return Output::Failure(committed.GetError());
    if (const auto hook = NativeStoragePreparedHook.load(std::memory_order_acquire))
        hook(storage.get(), storage->Budget.Id(), storage);
    std::array<AccessRange, 64> ranges{};
    for (std::size_t i = 0; i < descriptor.PartitionCount; ++i)
        ranges[i] = {descriptor.Partitions[i].Begin, descriptor.Partitions[i].End};
    NativeAccessBacking native;
    native.Base = descriptor.Base; native.ByteExtent = descriptor.ByteExtent;
    native.Alignment = descriptor.Alignment; native.LayoutRevision = descriptor.LayoutRevision;
    native.Partitions = {ranges.data(), descriptor.PartitionCount}; native.StorageOwner = storage;
    native.Authorize = [](const void* opaque, const AccessConsumer& consumer, std::uint32_t partition) -> std::uint32_t {
        const auto& stored = *static_cast<const Storage*>(opaque);
        TyeAccessConsumerV1 value{};
        value.StructSize = sizeof(value); value.RequestedMode = static_cast<std::uint32_t>(consumer.Mode);
        value.Owner = {{consumer.Owner.Module.Index, consumer.Owner.Module.Generation}, consumer.Owner.CodeGeneration};
        value.Scope.Kind = static_cast<std::uint32_t>(consumer.Scope.Kind);
        value.Scope.Identity = consumer.Scope.Identity; value.Scope.Generation = consumer.Scope.Generation;
        value.CommandHost = consumer.Command.Host; value.CommandSlot = consumer.Command.Slot;
        value.CommandGeneration = consumer.Command.Generation;
        return stored.Authorize(stored.Object, &value, partition);
    };
    auto result = RegisterProviderNative(std::move(native));
    if (result) storage->Adopted = true;
    return result;
}

Result<void> AccessRegistry::BindPublicationOwner(const void* owner,
    bool (*validate)(const void*, const HostCommandAccessGrantSet&, const HostAccessPublicationProjection*) noexcept,
    std::shared_ptr<PublicationVisibilityGate> gate) {
    if (_ownership != Ownership::Host)
        return Result<void>::Failure("access.publication_owner_required", "A temporary view cannot change the Host publication owner.");
    auto& proof = *_state->PublicationOwner;
    if (proof._detached || !owner || !validate || (proof._owner && proof._owner != owner) ||
        (proof._validate && proof._validate != validate) || (proof._gate && proof._gate != gate))
        return Result<void>::Failure("access.publication_owner_rebind", "A live Host publication owner and gate cannot be replaced.");
    proof._owner = owner; proof._validate = validate;
    if (gate) proof._gate = std::move(gate);
    return Result<void>::Success();
}
void AccessRegistry::DetachPublicationOwner() noexcept {
    if (_ownership != Ownership::Host) return;
    auto& proof = *_state->PublicationOwner;
    PublicationVisibilityGuard visibility(proof._gate);
    proof._owner = nullptr;
    proof._detached = true;
    { std::lock_guard lock(_state->Mutex); _state->Closed = true; }
    _state->UnlinkRoute();
}

Result<std::shared_ptr<const AccessRegistry::Grant>> AccessRegistry::BindNativeCommand(
    CommandBindContext& context, AsyncScopeIdentity scope, AccessBackingHandle handle,
    std::uint64_t revision, std::uint32_t partition, AccessMode mode) {
    using Output = Result<std::shared_ptr<const Grant>>;
    ModuleGenerationOwner provider;
    AsyncScopeIdentity providerScope;
    {
        std::scoped_lock lock(_state->Mutex);
        const auto* view = _state->Find(handle);
        if (_state->Closed || !view || view->ResourceProof)
            return Output::Failure("access.backing_unavailable", "A native Host backing is required.");
        provider = view->Backing->Owner; providerScope = view->Backing->Scope;
    }
    if (!context._binding || !context._owner.IsValid() || !context._capabilityProviderScopeSpecified ||
        std::find(context._capabilityProviders.begin(), context._capabilityProviders.end(), provider) == context._capabilityProviders.end() ||
        (providerScope != scope && providerScope != MakeStaticAsyncScopeIdentity(provider)))
        return Output::Failure("access.provider_outside_closure", "Host binding scope must authorize the exact provider before its policy is called.");
    auto grant = Bind(handle, revision, partition, {context._owner, scope, context._command, mode}, true);
    if (!grant) return grant;
    const std::array grants{grant.Value()};
    auto captured = CaptureCommandGrants(context, scope, grants);
    if (!captured) return Output::Failure(captured.GetError());
    return grant;
}

Result<std::shared_ptr<const AccessRegistry::Grant>> AccessRegistry::BindCommand(
    CommandBindContext& context, AsyncScopeIdentity scope, const TyeAccessRequestV1& request) {
    using Output = Result<std::shared_ptr<const Grant>>;
    const AccessBackingHandle handle{request.Backing.Index, request.Backing.Generation, request.Backing.Provider};
    ModuleGenerationOwner provider;
    bool resource = false;
    {
        std::scoped_lock lock(_state->Mutex);
        const auto* view = _state->Find(handle);
        if (_state->Closed || !view)
            return Output::Failure("access.backing_unavailable", "The original Host backing is unavailable.");
        resource = static_cast<bool>(view->ResourceProof);
        provider = view->Backing->Owner;
        if (resource && (request.PartitionOrdinal ||
            (request.LayoutRevision && request.LayoutRevision != view->Backing->Layout)))
            return Output::Failure("access.layout_mismatch", "Resource binding must retain the source layout and whole-resource partition.");
    }
    const auto mode = static_cast<AccessMode>(request.Mode);
    if (!resource) {
        if (request.Representation == TYE_ACCESS_REPRESENTATION_STABLE_VIEW || request.ViewKey.ViewId ||
            request.ViewKey.LayoutHash || request.ViewKey.Version || request.ViewKey.Reserved)
            return Output::Failure("access.representation_invalid", "Provider native backing has no Resource View representation.");
        return BindNativeCommand(context, scope, handle, request.LayoutRevision, request.PartitionOrdinal, mode);
    }
    if (!context._binding || !context._owner.IsValid() || !context._capabilityProviderScopeSpecified ||
        (provider.IsValid() && std::find(context._capabilityProviders.begin(), context._capabilityProviders.end(), provider) ==
            context._capabilityProviders.end()))
        return Output::Failure("access.provider_outside_closure", "The original Host Command closure must authorize the Resource provider.");
    auto grant = BindResource(handle, {context._owner, scope, context._command, mode},
        static_cast<AccessRepresentation>(request.Representation), request.ViewKey, true);
    if (!grant) return grant;
    const std::array grants{grant.Value()};
    auto captured = CaptureCommandGrants(context, scope, grants);
    if (!captured) return Output::Failure(captured.GetError());
    return grant;
}

Result<void> AccessRegistry::CaptureCommandGrants(CommandBindContext& context,
    AsyncScopeIdentity scope, std::span<const std::shared_ptr<const Grant>> grants) {
    if (!CommandAvailable() || !context._binding || !context._owner.IsValid() || !scope.IsValid() ||
        !context._command.IsValid() || grants.empty())
        return Result<void>::Failure("access.bind_context_invalid", "Host Command binding identity and grants are required.");
    const auto& previous = context._binding->_hostAccessGrants;
    const auto oldCount = previous ? previous->_entries.size() : 0;
    if (grants.size() > 64 - oldCount)
        return Result<void>::Failure("access.grant_limit", "A Command has at most 64 grant uses.");
    if (previous && (previous->Directory() != _state->Provider || previous->Command() != context._command ||
                     previous->Owner() != context._owner || previous->Scope() != scope))
        return Result<void>::Failure("access.bind_identity_mismatch", "The existing Host snapshot belongs to another binding.");
    for (const auto& grant : grants) {
        if (!grant || grant->_root->Provider != _state->Provider || grant->Consumer().Command != context._command ||
            grant->Consumer().Owner != context._owner || grant->Consumer().Scope != scope || !grant->AdmissionOpen())
            return Result<void>::Failure("access.bind_identity_mismatch", "Each grant must belong to this directory and exact Command binding.");
        if (grant->ProviderOwner() != context._owner &&
            (!context._capabilityProviderScopeSpecified ||
             std::find(context._capabilityProviders.begin(), context._capabilityProviders.end(), grant->ProviderOwner()) == context._capabilityProviders.end()))
            return Result<void>::Failure("access.provider_outside_closure", "The provider is absent from the actual Host binding closure.");
    }
    auto budget = _state->Reserve(sizeof(HostCommandAccessGrantSet) +
        (oldCount + grants.size()) * sizeof(HostCommandAccessGrantSet::Entry));
    if (!budget) return Result<void>::Failure(budget.GetError());
    try {
        auto captured = std::shared_ptr<HostCommandAccessGrantSet>(new HostCommandAccessGrantSet,
            [](HostCommandAccessGrantSet* value) noexcept {
                auto ledger = std::move(value->_ledger);
                auto publication = std::move(value->_publicationOwner);
                // The original bounded entries and their code/proof owners
                // must outlive both the entries allocation and this set.
                std::array<std::shared_ptr<const void>, 64> grants{};
                for (std::size_t i = 0; i < value->_entries.size(); ++i)
                    grants[i] = value->_entries[i].Grant;
                auto budget = std::move(value->_budget);
                delete value;
            });
        captured->_ledger = _state->Ledger;
        captured->_budget = std::move(budget).Value();
        captured->_publicationOwner = _state->PublicationOwner;
        captured->_directory = _state->Provider;
        captured->_command = context._command; captured->_owner = context._owner; captured->_scope = scope;
        captured->_entries.reserve(oldCount + grants.size());
        if (previous) {
            captured->_entries = previous->_entries;
        }
        auto binding = *context._binding;
        for (const auto& grant : grants) {
            auto& entry = captured->_entries.emplace_back();
            entry.Provider = grant->ProviderOwner(); entry.ProviderScope = grant->ProviderScope();
            entry.Begin = grant->Range().Begin; entry.End = grant->Range().End; entry.LayoutRevision = grant->LayoutRevision();
            entry.Grant = grant;
            entry.Handle = grant->Handle();
            entry.Mode = static_cast<std::uint32_t>(grant->Consumer().Mode);
            entry.PreparationValid = [](const void* p) noexcept { return static_cast<const Grant*>(p)->PublicationReady(); };
            entry.NativeAdmissionValid = [](const void* p) noexcept {
                const auto& g = *static_cast<const Grant*>(p);
                return !g._root->Revoked.load() &&
                    (!g._root->Session || g._root->Session->AdmissionOpen()) &&
                    (!g._resourceProof || g._resourceProof->Access().Layout.Validate(
                        g._resourceProof->Access().Layout.Context, g._resourceProof->Access().Key,
                        g._resourceProof->Access().Layout.Revision));
            };
            if (grant->_resourceProof) {
                entry.Admission = grant->_resourceProof->NewUseAdmissionRoute();
                entry.StableView = grant->Representation() == AccessRepresentation::StableView;
                entry.AdmitGuard = [](const void* p, std::uint64_t execution, std::uint64_t epoch) -> Result<std::shared_ptr<void>> {
                    const auto& g = *static_cast<const Grant*>(p);
                    const auto command = g._consumer.Command;
                    auto admitted = ResourceAccessProof::AdmitAccess(g._resourceProof,
                        {execution, epoch, command.Host, command.Slot, command.Generation},
                        g._consumer.Mode == AccessMode::Write ? CommandAccessMode::Write : CommandAccessMode::Read,
                        g.Representation() == AccessRepresentation::StableView);
                    if (!admitted) return Result<std::shared_ptr<void>>::Failure(admitted.GetError());
                    return Result<std::shared_ptr<void>>::Success(std::move(admitted).Value());
                };
                entry.BorrowGuard = [](void* p, CommandAccessMode mode) -> Result<HostAccessGuardView> {
                    auto borrowed = static_cast<ResourceAccessInvocation*>(p)->Borrow(mode);
                    if (!borrowed) return Result<HostAccessGuardView>::Failure(borrowed.GetError());
                    const auto& view = borrowed.Value();
                    return Result<HostAccessGuardView>::Success({{view.Token.Id, view.Token.Generation},
                        static_cast<const std::byte*>(view.Payload), view.PayloadSize});
                };
                entry.ReleaseGuard = [](void* p, HostAccessGuardToken token) {
                    return static_cast<ResourceAccessInvocation*>(p)->Release({token.Id, token.Provider});
                };
                entry.QueryNativeGuard = [](void* p, HostAccessGuardToken token) {
                    return ResourceBorrowMetadata(static_cast<ResourceAccessInvocation*>(p)->QueryNative({token.Id, token.Provider}));
                };
                entry.QueryTaskNativeGuard = [](void* p, HostAccessGuardToken token, const HostBorrowIdentity& identity) {
                    return ResourceBorrowMetadata(static_cast<ResourceAccessInvocation*>(p)->QueryTaskNative({token.Id, token.Provider}, identity));
                };
                entry.BorrowViewGuard = [](void* p) { return static_cast<ResourceAccessInvocation*>(p)->BorrowView(); };
                entry.QueryViewGuard = [](void* p, HostAccessGuardToken token) {
                    return static_cast<ResourceAccessInvocation*>(p)->QueryView({token.Id, token.Provider});
                };
                entry.ReserveGuard = [](void* p, CommandAccessMode mode, const HostBorrowIdentity& origin) -> Result<std::shared_ptr<void>> {
                    auto value = static_cast<ResourceAccessInvocation*>(p)->Reserve(mode, origin);
                    if (!value) return Result<std::shared_ptr<void>>::Failure(value.GetError());
                    return Result<std::shared_ptr<void>>::Success(std::move(value).Value());
                };
                entry.EndGuardOccupation = [](void* p) noexcept { static_cast<ResourceAccessReservation*>(p)->ReleasePhysical(); };
                entry.BorrowTaskGuard = [](void* p, const std::shared_ptr<void>& reservation,
                    const HostBorrowIdentity& identity, CommandAccessMode mode) -> Result<HostAccessGuardView> {
                    auto value = static_cast<ResourceAccessInvocation*>(p)->BorrowTask(
                        std::static_pointer_cast<ResourceAccessReservation>(reservation), identity, mode);
                    if (!value) return Result<HostAccessGuardView>::Failure(value.GetError());
                    const auto& view = value.Value();
                    return Result<HostAccessGuardView>::Success({{view.Token.Id, view.Token.Generation},
                        static_cast<const std::byte*>(view.Payload), view.PayloadSize});
                };
                entry.ReleaseTaskGuard = [](void* p, HostAccessGuardToken token, const HostBorrowIdentity& identity) {
                    return static_cast<ResourceAccessInvocation*>(p)->ReleaseTask({token.Id, token.Provider}, identity);
                };
                entry.BorrowTaskViewGuard = [](void* p, const std::shared_ptr<void>& reservation, const HostBorrowIdentity& identity) {
                    return static_cast<ResourceAccessInvocation*>(p)->BorrowTaskView(
                        std::static_pointer_cast<ResourceAccessReservation>(reservation), identity);
                };
                entry.QueryTaskViewGuard = [](void* p, HostAccessGuardToken token, const HostBorrowIdentity& identity) {
                    return static_cast<ResourceAccessInvocation*>(p)->QueryTaskView({token.Id, token.Provider}, identity);
                };
                if (grant->Consumer().Mode == AccessMode::Write) entry.WriteMask = 1;
                else entry.ReadMask = 1;
            } else {
                entry.NativeBase = reinterpret_cast<const std::byte*>(grant->_root->Address);
                if (grant->Consumer().Mode == AccessMode::StructureWrite) entry.WriteMask = ~std::uint64_t{0};
                else {
                    const auto mask = std::uint64_t{1} << (grant->Footprint().back().Key.Type - 1);
                    if (grant->Consumer().Mode == AccessMode::Write) entry.WriteMask = mask;
                    else entry.ReadMask = mask;
                }
                entry.AcquireNativeUse = [](const void* p, std::uint64_t reads, std::uint64_t writes, bool commit) noexcept {
                    auto& root = *static_cast<const Grant*>(p)->_root;
                    if (root.Writers & (reads | writes)) return false;
                    for (std::size_t i = 0; i < root.Readers.size(); ++i) {
                        const auto bit = std::uint64_t{1} << i;
                        if (((writes & bit) && root.Readers[i]) ||
                            ((reads & bit) && root.Readers[i] == std::numeric_limits<std::uint64_t>::max())) return false;
                    }
                    if (!commit) return true;
                    root.Writers |= writes;
                    for (std::size_t i = 0; i < root.Readers.size(); ++i)
                        if (reads & (std::uint64_t{1} << i)) ++root.Readers[i];
                    return true;
                };
                entry.ReleaseNativeUse = [](const void* p, std::uint64_t reads, std::uint64_t writes) noexcept {
                    auto& root = *static_cast<const Grant*>(p)->_root;
                    root.Writers &= ~writes;
                    for (std::size_t i = 0; i < root.Readers.size(); ++i)
                        if (reads & (std::uint64_t{1} << i)) --root.Readers[i];
                };
            }
            for (const auto& access : grant->Footprint()) {
                entry.Accesses[entry.AccessCount++] = access;
                auto added = binding.Declare(context._command, access.Key, access.Mode, access.DebugName, access.Layout);
                if (!added) return added;
            }
        }
        // Declaration merging may have promoted an earlier read to Write.
        for (const auto& access : binding.Accesses) {
            if (access.Key.Domain == CanonicalAccessDomain &&
                !captured->Covers(access.Command, access.Key, access.Mode, access.Layout))
                return Result<void>::Failure("access.unproven_declaration", "The merged canonical declaration exceeds the Host grant set.");
        }
        auto committed = captured->_budget.Commit();
        if (!committed) return committed;
        binding._hostAccessGrants = std::move(captured);
        *context._binding = std::move(binding);
        return Result<void>::Success();
    } catch (...) {
        return Result<void>::Failure("access.allocation_failed", "Host grant snapshot preparation failed without changing the binding.");
    }
}

Result<AccessBackingHandle> AccessRegistry::FromResource(
    std::shared_ptr<const ResourceAccessProof> proof, AsyncScopeIdentity scope) {
    using Output = Result<AccessBackingHandle>;
    if (!proof || !scope.IsValid() || !proof->IsCurrent())
        return Output::Failure("access.resource_source_stale", "An active original Resource proof and Host scope are required.");
    auto state = _state;
    std::shared_ptr<Root> prepared;
    auto scratch = state->Reserve(state->Roots.size() * sizeof(std::shared_ptr<Root>));
    if (!scratch) return Output::Failure(scratch.GetError());
    std::vector<std::shared_ptr<Root>> observed;
    try { observed.reserve(state->Roots.size()); }
    catch (...) { return Output::Failure("access.allocation_failed", "Resource root comparison preparation failed."); }
    std::scoped_lock lock(state->Mutex);
    if (state->Closed || !proof->IsCurrent()) return Output::Failure("access.resource_source_stale", "Resource source changed or Host closed before registration.");
    const auto view = state->FreeView();
    std::size_t freeRoot = state->Roots.size();
    for (std::size_t i = 0; i < state->Roots.size(); ++i) {
        observed.push_back(state->Roots[i].lock());
        const auto& root = observed.back();
        if (!root) { freeRoot = i; continue; }
        if (root->ResourceKey == proof->Access().Key &&
            root->StorageOwner.get() == proof->_payload.get() &&
            root->Layout == proof->Access().Layout.Revision && root->ResourceRevision == proof->PayloadRevision())
            prepared = root;
        if (!root->ResourceKey.IsValid() && proof->_address < root->Address + root->Extent &&
            root->Address < proof->_address + proof->_extent)
            return Output::Failure("access.root_overlap", "Resource storage cannot also be registered as an independent native root.");
    }
    if (view == state->Views.size() || (!prepared && freeRoot == state->Roots.size()))
        return Output::Failure("access.capacity_exhausted", "Resource source directory capacity is exhausted.");
    try {
        if (!prepared) {
            auto reserved = state->Reserve(sizeof(Root));
            if (!reserved) return Output::Failure(reserved.GetError());
            prepared = Root::Create();
            prepared->Ledger = state->Ledger; prepared->Budget = std::move(reserved).Value();
            prepared->Provider = state->Provider;
            prepared->Scope = MakeStaticAsyncScopeIdentity(proof->_providerOwner);
            prepared->StorageOwner = proof->_payload; // original Manager payload, no new storage owner
            prepared->Owner = proof->_providerOwner;
            prepared->ResourceKey = proof->Access().Key; prepared->ResourceRevision = proof->PayloadRevision();
            prepared->Layout = proof->Access().Layout.Revision;
            prepared->Address = proof->_address; prepared->Extent = proof->_extent; prepared->Alignment = proof->_alignment;
            auto committed = prepared->Budget.Commit();
            if (!committed) return Output::Failure(committed.GetError());
            state->Roots[freeRoot] = prepared;
        }
        state->Views[view].Value.emplace(State::View{prepared, {0, prepared->Extent}, false, std::move(proof), scope});
        return Output::Success({static_cast<std::uint32_t>(view), state->Views[view].Generation, state->Provider});
    } catch (...) { return Output::Failure("access.allocation_failed", "Resource source registration failed without publishing a view."); }
}

Result<std::shared_ptr<const AccessRegistry::Grant>> AccessRegistry::BindResource(
    AccessBackingHandle handle, AccessConsumer consumer, AccessRepresentation representation,
    TyeResourceViewKeyV1 requestedView, bool dependencyApproved) {
    using Output = Result<std::shared_ptr<const Grant>>;
    auto state = _state;
    std::shared_ptr<Root> root;
    std::shared_ptr<const ResourceAccessProof> proof;
    std::shared_ptr<const ResourceAccessProof> source;
    {
        std::scoped_lock lock(state->Mutex);
        const auto* view = state->Find(handle);
        if (state->Closed || !view || !view->ResourceProof)
            return Output::Failure("access.resource_source_invalid", "This handle is not a Resource source.");
        root = view->Backing; proof = view->ResourceProof;
        if (!consumer.Owner.IsValid() || consumer.Owner != proof->ConsumerOwner() ||
            consumer.Command != proof->Access().Command || consumer.Scope != view->ResourceScope ||
            (!dependencyApproved && root->Owner.IsValid() && root->Owner != consumer.Owner))
            return Output::Failure("access.consumer_unauthorized", "The original consumer and Host dependency closure are required.");
    }
    source = proof;
    if (source->_sourceScope && !source->_bindingSource) {
        auto refreshed = source->_refreshSourceMode
            ? source->_sourceScope->CaptureAcquisitionProof(source->_acquisition)
            : source->_sourceScope->CaptureAcquisitionProof(source->_acquisition, source->Access().Mode);
        if (!refreshed) return Output::Failure(refreshed.GetError());
        if (!source->SameVersion(*refreshed.Value()))
            return Output::Failure("access.resource_source_stale", "Refreshing declarations cannot replace the exported Resource version.");
        proof = std::move(refreshed).Value();
    }
    if (!proof->IsCurrent()) return Output::Failure("access.resource_source_stale", "The source version or preparation authority expired.");
    const bool inherited = representation == AccessRepresentation::Inherit;
    const auto declaredView = proof->View();
    const bool hasNative = proof->HasNativeDeclaration(), hasView = declaredView.ViewId != 0;
    const bool emptyView = requestedView.ViewId == 0 && requestedView.LayoutHash == 0 &&
        requestedView.Version == 0 && requestedView.Reserved == 0;
    if (representation == AccessRepresentation::Inherit) {
        if (!emptyView) return Output::Failure("access.representation_invalid", "INHERIT cannot supply a view key.");
        if (hasNative && hasView) return Output::Failure("access.representation_ambiguous", "Select from the complete original declaration set.");
        if (!hasNative && !hasView) return Output::Failure("access.representation_required", "No borrowable representation was declared.");
        representation = hasNative ? AccessRepresentation::Native : AccessRepresentation::StableView;
        if (hasView) requestedView = declaredView;
    }
    if (consumer.Mode != AccessMode::Read && consumer.Mode != AccessMode::Write)
        return Output::Failure("access.resource_mode_invalid", "Resource sources do not grant StructureWrite.");
    const auto mode = consumer.Mode == AccessMode::Write ? CommandAccessMode::Write : CommandAccessMode::Read;
    if ((representation == AccessRepresentation::Native && (!emptyView || !proof->AllowsNative(mode))) ||
        (representation == AccessRepresentation::StableView &&
            (requestedView.ViewId != declaredView.ViewId || requestedView.LayoutHash != declaredView.LayoutHash ||
             requestedView.Version != declaredView.Version || requestedView.Reserved != declaredView.Reserved || !proof->AllowsView(mode))) ||
        (representation != AccessRepresentation::Native && representation != AccessRepresentation::StableView))
        return Output::Failure("access.representation_denied", "The selected representation or mode was not declared.");
    try {
        auto reserved = state->Reserve(sizeof(Grant));
        if (!reserved) return Output::Failure(reserved.GetError());
        auto grant = Grant::Create();
        grant->_root = root; grant->_resourceProof = proof; grant->_consumer = consumer;
        grant->_representation = representation; grant->_range = {0, root->Extent};
        grant->_budget = std::move(reserved).Value();
        // Declaration refresh may allocate new layout evidence. Keep the
        // exported source's exact compiler proof; SameVersion above guarantees
        // that refreshed representation metadata still names that version.
        grant->_footprint[0] = source->Access(); grant->_footprint[0].Mode = mode; grant->_count = 1;
        auto committed = grant->_budget.Commit();
        if (!committed) return Output::Failure(committed.GetError());
        if (inherited && proof->_sourceScope) {
            auto retained = proof->_sourceScope->RetainInheritedSelection(proof->_acquisition,
                representation == AccessRepresentation::StableView);
            if (!retained) return Output::Failure(retained.GetError());
            grant->_inheritedSelection = true;
        }
        std::scoped_lock lock(state->Mutex);
        const auto* view = state->Find(handle);
        if (state->Closed || !view || view->ResourceProof != source || !proof->IsCurrent())
            return Output::Failure("access.resource_source_stale", "The source retired before grant publication.");
        if (!state->NextGrant) return Output::Failure("access.grant_identity_exhausted", "Grant identity is exhausted.");
        grant->_handle = {TakeIdentity(state->NextGrant), 1, state->Provider};
        return Output::Success(std::move(grant));
    } catch (...) { return Output::Failure("access.allocation_failed", "Resource grant preparation failed."); }
}

void AccessProviderSession::Publish() noexcept {
    PublicationVisibilityGuard visibility(_publicationOwner->Gate());
    std::scoped_lock lock(_mutex);
    if (!_retired) _published = true;
}
void AccessProviderSession::Prepare() noexcept {
    PublicationVisibilityGuard visibility(_publicationOwner->Gate());
    std::scoped_lock lock(_mutex); _prepared = true;
}
void AccessProviderSession::Abort() noexcept {
    PublicationVisibilityGuard visibility(_publicationOwner->Gate());
    std::scoped_lock lock(_mutex);
    if (!_retired) _prepared = false;
}
void AccessProviderSession::Retire() noexcept {
    AccessRegistry::RetireSession(*this);
}
void AccessRegistry::RetireSession(AccessProviderSession& session) noexcept {
    auto state = std::static_pointer_cast<State>(session._directory.lock());
    {
        PublicationVisibilityGuard visibility(session._publicationOwner->Gate());
        std::scoped_lock sessionLock(session._mutex);
        session._retired = true;
        if (state) {
            std::scoped_lock stateLock(state->Mutex);
            for (auto& slot : state->Sessions)
                if (slot.Identity == session._instance) { slot = {}; break; }
        }
    }
    if (!state) return;
    // Transfer all remaining exact-session views to original Host cleanup.
    // Previously admitted grants retain their roots. Drop module owners only
    // after publication/session/directory locks have all been released.
    for (auto& slot : state->Views) {
        std::optional<State::View> released;
        {
            std::lock_guard lock(state->Mutex);
            if (!slot.Value || slot.Value->Backing->Session.get() != &session) continue;
            slot.Value->Backing->Revoked.store(true);
            released = std::move(slot.Value); slot.Value.reset(); AdvanceIdentity(slot.Generation);
        }
    }
}
bool AccessProviderSession::AdmissionOpen() const noexcept {
    std::scoped_lock lock(_mutex);
    return _published && !_prepared && !_retired;
}
bool AccessProviderSession::PreparationOpen() const noexcept {
    std::scoped_lock lock(_mutex);
    return !_prepared && !_retired;
}
bool AccessProviderSession::ProviderGranted() const noexcept {
    return _grant.IsValid() && _grant.Scope == _scope && _codeLifetime &&
        _grant.Selection && _grant.Selection->Allows(TYE_ACCESS_PROVIDER_INTERFACE_ID,
            TYE_ACCESS_PROVIDER_CONTRACT_HASH, TYE_ACCESS_PROVIDER_VERSION,
            TYE_ABI_HOST_SCOPE_OBJECT, TYE_ABI_HOST_EXTENSION_LIFETIME_HANDLE) &&
        _grant.PlanFingerprint == ComputeAsyncRuntimePlanFingerprint(_owner, _grant) &&
        HasAsyncHostFeature(_grant.GrantedFeatures, AsyncHostFeature::AccessGrant);
}
Result<std::shared_ptr<AccessProviderSession>> AccessRegistry::CreateProviderSession(
    ModuleGenerationOwner owner, AsyncScopeIdentity scope, const AsyncRuntimeGrant* grant,
    std::shared_ptr<const void> codeLifetime) {
    using Output = Result<std::shared_ptr<AccessProviderSession>>;
    if (!owner.IsValid() || !scope.IsValid())
        return Output::Failure("access.session_identity_invalid", "An exact object owner and scope are required.");
    auto reservation = _state->Reserve(sizeof(AccessProviderSession));
    if (!reservation) return Output::Failure(reservation.GetError());
    try {
        auto session = std::shared_ptr<AccessProviderSession>(
            new AccessProviderSession{}, [](AccessProviderSession* value) noexcept {
                auto ledger = std::move(value->_ledger);
                auto owner = std::move(value->_publicationOwner);
                auto code = std::move(value->_codeLifetime);
                auto budget = std::move(value->_budget);
                delete value;
            });
        session->_ledger = _state->Ledger;
        session->_budget = std::move(reservation).Value();
        session->_publicationOwner = _state->PublicationOwner;
        session->_directory = _state;
        session->_ownerThread = State::CurrentThreadIdentity();
        if (!session->_ownerThread) return Output::Failure("access.session_identity_exhausted", "Provider thread identity is exhausted.");
        session->_codeLifetime = std::move(codeLifetime);
        if (grant) session->_grant = *grant;
        session->_owner = owner; session->_scope = scope; session->_provider = _state->Provider;
        auto committed = session->_budget.Commit();
        if (!committed) return Output::Failure(committed.GetError());
        std::scoped_lock lock(_state->Mutex);
        if (_state->Closed) return Output::Failure("access.session_closed", "The Host directory is detached.");
        auto free = _state->Sessions.end();
        if (session->ProviderGranted()) {
            for (auto it = _state->Sessions.begin(); it != _state->Sessions.end(); ++it)
                if (it->Session.expired()) { free = it; break; }
            if (free == _state->Sessions.end()) return Output::Failure("access.session_capacity_exhausted", "The bounded original session index is full.");
        }
        session->_instance = State::RouteOwner().Issue();
        if (!session->_instance) return Output::Failure("access.session_identity_exhausted", "Object session identity is exhausted.");
        if (free != _state->Sessions.end()) { free->Identity = session->_instance; free->Session = session; }
        return Output::Success(std::move(session));
    } catch (...) { return Output::Failure("access.allocation_failed", "Object session preparation failed."); }
}

Result<AccessBackingHandle> AccessRegistry::RegisterNative(const NativeAccessBacking& d) {
    const auto address = reinterpret_cast<std::uintptr_t>(d.Base);
    if (!d.Owner.IsValid() || !d.Scope.IsValid() || !d.Base || !d.ByteExtent || !d.LayoutRevision ||
        !d.Alignment || (d.Alignment & (d.Alignment - 1)) || address % d.Alignment ||
        d.ByteExtent > std::numeric_limits<std::uintptr_t>::max() - address ||
        d.Partitions.empty() || d.Partitions.size() > 64 || !d.StorageOwner || !d.CodeLifetime || !d.Authorize)
        return Result<AccessBackingHandle>::Failure("access.invalid_descriptor", "Native backing requires exact owner, extent, layout and lifetime.");
    for (std::size_t i = 0; i < d.Partitions.size(); ++i) {
        const auto range = d.Partitions[i];
        if (range.Begin >= range.End || range.End > d.ByteExtent || range.Begin % d.Alignment || range.End % d.Alignment)
            return Result<AccessBackingHandle>::Failure("access.range_invalid", "Partitions must be nonempty aligned intervals within the root.");
        for (std::size_t j = 0; j < i; ++j)
            if (range.Begin < d.Partitions[j].End && d.Partitions[j].Begin < range.End)
                return Result<AccessBackingHandle>::Failure("access.partition_overlap", "Root partitions must not overlap.");
    }
    // Declared before the lock so even failed publication releases owners outside it.
    std::shared_ptr<Root> prepared;
    auto state = _state;
    auto scratch = state->Reserve(state->Roots.size() * sizeof(std::shared_ptr<Root>));
    if (!scratch) return Result<AccessBackingHandle>::Failure(scratch.GetError());
    std::vector<std::shared_ptr<Root>> observed;
    try { observed.reserve(state->Roots.size()); }
    catch (...) { return Result<AccessBackingHandle>::Failure("access.allocation_failed", "Root comparison preparation failed."); }
    std::unique_lock<std::mutex> sessionLock;
    if (d.Session) {
        sessionLock = std::unique_lock(d.Session->_mutex);
        if (d.Session->_provider != state->Provider || d.Session->_owner != d.Owner ||
            d.Session->_scope != d.Scope || d.Session->_prepared || d.Session->_retired)
            return Result<AccessBackingHandle>::Failure("access.session_closed", "The exact provider session must admit registration.");
    }
    std::scoped_lock lock(state->Mutex);
    if (_providerSession && (d.Session != _providerSession || !ProviderAllowedLocked(true, false)))
        return Result<AccessBackingHandle>::Failure("access.session_closed", "Provider registration requires this live preparation session and thread.");
    const auto view = state->FreeView();
    std::size_t freeRoot = state->Roots.size();
    for (std::size_t i = 0; i < state->Roots.size(); ++i) {
        observed.push_back(state->Roots[i].lock());
        if (const auto& root = observed.back()) {
            if (address < root->Address + root->Extent && root->Address < address + d.ByteExtent)
                return Result<AccessBackingHandle>::Failure("access.root_overlap", "Known overlapping storage must use the existing root and aliases.");
        } else freeRoot = i;
    }
    if (view == state->Views.size() || freeRoot == state->Roots.size() || !state->NextIdentity)
        return Result<AccessBackingHandle>::Failure("access.capacity_exhausted", "Backing directory capacity or identity is exhausted.");
    auto reserved = state->Reserve(sizeof(Root));
    if (!reserved) return Result<AccessBackingHandle>::Failure(reserved.GetError());
    try {
        prepared = Root::Create();
        prepared->Ledger = state->Ledger;
        prepared->Budget = std::move(reserved).Value();
        prepared->CodeLifetime = d.CodeLifetime; prepared->StorageOwner = d.StorageOwner;
        prepared->Session = d.Session;
        prepared->Owner = d.Owner; prepared->Scope = d.Scope;
        prepared->Address = address; prepared->Extent = d.ByteExtent; prepared->Alignment = d.Alignment;
        prepared->Layout = d.LayoutRevision; prepared->Provider = state->Provider;
        prepared->Authorize = d.Authorize; prepared->Count = d.Partitions.size();
        std::copy(d.Partitions.begin(), d.Partitions.end(), prepared->Partitions.begin());
        auto committed = prepared->Budget.Commit();
        if (!committed) return Result<AccessBackingHandle>::Failure(committed.GetError());
        prepared->Identity = TakeIdentity(state->NextIdentity);
        state->Roots[freeRoot] = prepared;
        state->Views[view].Value.emplace(State::View{prepared, {0, d.ByteExtent}, false});
        return Result<AccessBackingHandle>::Success({static_cast<std::uint32_t>(view), state->Views[view].Generation, state->Provider});
    } catch (...) { return Result<AccessBackingHandle>::Failure("access.allocation_failed", "Backing publication failed without transferring ownership."); }
}

Result<AccessBackingHandle> AccessRegistry::Alias(ModuleGenerationOwner owner, AccessBackingHandle handle,
    std::uint64_t offset, std::uint64_t length) {
    auto state = _state;
    std::shared_ptr<Root> root;
    {
        std::scoped_lock lock(state->Mutex);
        auto* view = state->Find(handle);
        if (!view) return Result<AccessBackingHandle>::Failure("access.backing_unavailable", "Alias requires its live provider root.");
        root = view->Backing;
    }
    std::unique_lock<std::mutex> sessionLock;
    if (root->Session) {
        sessionLock = std::unique_lock(root->Session->_mutex);
        if (root->Session->_prepared || root->Session->_retired)
            return Result<AccessBackingHandle>::Failure("access.session_closed", "Provider session admission is closed.");
    }
    std::scoped_lock lock(state->Mutex);
    auto* view = state->Find(handle);
    if (_providerSession && (root->Session != _providerSession || !ProviderAllowedLocked(true, false)))
        return Result<AccessBackingHandle>::Failure("access.session_closed", "Provider aliases require the exact preparation session and thread.");
    if (!view || view->ResourceProof || view->Backing != root || root->Owner != owner || root->Revoked.load())
        return Result<AccessBackingHandle>::Failure("access.backing_unavailable", "Alias requires its live provider root.");
    if (view->Alias || !length || offset > root->Extent || length > root->Extent - offset ||
        offset % root->Alignment || length % root->Alignment)
        return Result<AccessBackingHandle>::Failure("access.alias_range_invalid", "Alias offsets are aligned and relative to the canonical root.");
    const auto index = state->FreeView();
    if (index == state->Views.size()) return Result<AccessBackingHandle>::Failure("access.capacity_exhausted", "No backing view slot remains.");
    state->Views[index].Value.emplace(State::View{root, {offset, offset + length}, true});
    return Result<AccessBackingHandle>::Success({static_cast<std::uint32_t>(index), state->Views[index].Generation, state->Provider});
}

Result<std::shared_ptr<const AccessRegistry::Grant>> AccessRegistry::Bind(AccessBackingHandle handle,
    std::uint64_t revision, std::uint32_t partition, AccessConsumer consumer, bool dependencyApproved) {
    using Output = Result<std::shared_ptr<const Grant>>;
    std::shared_ptr<Root> root;
    AccessRange range;
    auto state = _state;
    // Capture only lifetime under the directory lock, then take session before
    // directory for both validation and publication. Module policy takes neither.
    {
        std::scoped_lock lock(state->Mutex);
        auto* view = state->Find(handle);
        if (state->Closed || !view) return Output::Failure("access.backing_unavailable", "Backing is stale or the Host closed.");
        root = view->Backing;
    }
    {
        std::unique_lock<std::mutex> sessionLock;
        if (root->Session) {
            sessionLock = std::unique_lock(root->Session->_mutex);
            if (root->Session->_prepared || root->Session->_retired)
                return Output::Failure("access.session_closed", "Provider session admission is closed.");
        }
        std::scoped_lock lock(state->Mutex);
        auto* view = state->Find(handle);
        if (state->Closed || !view || view->ResourceProof || view->Backing != root || root->Revoked.load()) return Output::Failure("access.backing_unavailable", "Backing is stale, Resource-owned, revoked or the Host closed.");
        if (!consumer.Owner.IsValid() || !consumer.Scope.IsValid() || !consumer.Command.IsValid() ||
            static_cast<unsigned>(consumer.Mode) > static_cast<unsigned>(AccessMode::StructureWrite) ||
            (!dependencyApproved && (consumer.Owner != root->Owner || consumer.Scope != root->Scope)))
            return Output::Failure("access.consumer_unauthorized", "Host dependency and scope closure must precede provider authorization.");
        if (revision != root->Layout || partition >= root->Count)
            return Output::Failure("access.stale_layout", "Partition ordinal and layout must match the registered version.");
        if (consumer.Mode == AccessMode::StructureWrite) {
            if (view->Alias || partition) return Output::Failure("access.structure_requires_root", "StructureWrite requires the full canonical root.");
            range = {0, root->Extent};
        } else {
            range = {std::max(view->Range.Begin, root->Partitions[partition].Begin),
                     std::min(view->Range.End, root->Partitions[partition].End)};
            if (range.Begin >= range.End) return Output::Failure("access.partition_outside_view", "Alias has no bytes in this partition.");
        }
    }
    try {
        // Module policy is called without the registry lock. A reentrant revoke
        // or release is revalidated before grant publication below.
        if (root->Authorize(root->StorageOwner.get(), consumer, partition) != 1)
            return Output::Failure("access.provider_denied", "Provider did not authorize this consumer.");
        auto reserved = state->Reserve(sizeof(Grant));
        if (!reserved) return Output::Failure(reserved.GetError());
        auto grant = Grant::Create();
        grant->_root = root; grant->_consumer = consumer; grant->_range = range;
        grant->_budget = std::move(reserved).Value();
        grant->_footprint[0] = {consumer.Command, {CanonicalAccessDomain, root->Provider, root->Identity, 0},
            consumer.Mode == AccessMode::StructureWrite ? CommandAccessMode::Write : CommandAccessMode::Read, {}, {}};
        grant->_count = 1;
        if (consumer.Mode != AccessMode::StructureWrite) {
            grant->_footprint[1] = {consumer.Command, {CanonicalAccessDomain, root->Provider, root->Identity, partition + 1ull},
                consumer.Mode == AccessMode::Write ? CommandAccessMode::Write : CommandAccessMode::Read, {}, {}};
            grant->_count = 2;
        }
        auto committed = grant->_budget.Commit();
        if (!committed) return Output::Failure(committed.GetError());
        std::unique_lock<std::mutex> sessionLock;
        if (root->Session) {
            sessionLock = std::unique_lock(root->Session->_mutex);
            if (root->Session->_prepared || root->Session->_retired)
                return Output::Failure("access.session_closed", "Provider closed admission during authorization.");
        }
        std::scoped_lock lock(state->Mutex);
        auto* view = state->Find(handle);
        if (state->Closed || !view || view->Backing != root || root->Revoked.load())
            return Output::Failure("access.backing_unavailable", "Backing changed during authorization.");
        if (!state->NextGrant) return Output::Failure("access.grant_identity_exhausted", "Grant identity is exhausted.");
        grant->_handle = {TakeIdentity(state->NextGrant), 1, state->Provider};
        return Output::Success(std::move(grant));
    } catch (...) { return Output::Failure("access.authorization_failed", "Grant preparation or provider authorization failed."); }
}
Result<void> AccessRegistry::Revoke(ModuleGenerationOwner owner, AccessBackingHandle handle) {
    PublicationVisibilityGuard visibility(_state->PublicationOwner->Gate());
    std::unique_lock<std::mutex> sessionLock;
    if (_providerSession) sessionLock = std::unique_lock(_providerSession->_mutex);
    std::scoped_lock lock(_state->Mutex);
    auto* view = _state->Find(handle);
    if (_providerSession && (!ProviderAllowedLocked(false, false) || owner != _providerSession->_owner ||
        !view || view->Backing->Session != _providerSession))
        return Result<void>::Failure("access.session_closed", "Revoke requires the exact open Provider session and owner thread.");
    if (!view || view->ResourceProof || view->Backing->Owner != owner) return Result<void>::Failure("access.backing_unavailable", "Only a native provider may revoke its backing; Resource uses its original authority.");
    view->Backing->Revoked.store(true);
    return Result<void>::Success();
}
Result<void> AccessRegistry::Release(ModuleGenerationOwner owner, AccessBackingHandle handle) {
    std::optional<State::View> released;
    {
        std::unique_lock<std::mutex> sessionLock;
        if (_providerSession) sessionLock = std::unique_lock(_providerSession->_mutex);
        std::scoped_lock lock(_state->Mutex);
        auto* view = _state->Find(handle);
        if (_providerSession && (!ProviderAllowedLocked(false, true) || owner != _providerSession->_owner ||
            !view || view->Backing->Session != _providerSession))
            return Result<void>::Failure("access.session_closed", "Release requires the exact live Provider session and owner thread.");
        if (!view || (view->ResourceProof ? view->ResourceProof->ConsumerOwner() : view->Backing->Owner) != owner)
            return Result<void>::Failure("access.backing_unavailable", "Only the original view owner may release its backing view.");
        auto& slot = _state->Views[handle.Index];
        released = std::move(slot.Value); slot.Value.reset(); AdvanceIdentity(slot.Generation);
    }
    return Result<void>::Success();
}
ModuleGenerationOwner AccessRegistry::Grant::ProviderOwner() const noexcept { return _root->Owner; }
std::shared_ptr<AccessRegistry::Grant> AccessRegistry::Grant::Create() {
    return std::shared_ptr<Grant>(new Grant{}, [](Grant* value) noexcept {
        auto root = value->_root;
        auto proof = value->_resourceProof;
        const std::array layouts{value->_footprint[0].Layout.Lifetime, value->_footprint[1].Layout.Lifetime};
        auto budget = std::move(value->_budget);
        // Keep the original proof in the value for inherited-selection cleanup.
        // Stack owners cover footprint destruction, complete delete and refund.
        delete value;
    });
}
AccessRegistry::Grant::~Grant() {
    if (_inheritedSelection && _resourceProof && _resourceProof->_sourceScope)
        _resourceProof->_sourceScope->ReleaseInheritedSelection(_resourceProof->_acquisition);
}
std::uint64_t AccessRegistry::Grant::LayoutRevision() const noexcept { return _root->Layout; }
AsyncScopeIdentity AccessRegistry::Grant::ProviderScope() const noexcept { return _root->Scope; }
bool AccessRegistry::Grant::AdmissionOpen() const noexcept {
    // Only prepared grants use the captured revision; no runtime bridge calls this.
    if (_resourceProof) return _resourceProof->IsCurrent();
    return !_root->Revoked.load() && (!_root->Session || _root->Session->PreparationOpen());
}
bool AccessRegistry::Grant::PublicationReady() const noexcept {
    return AdmissionOpen() && (!_resourceProof || _resourceProof->PublicationReady());
}
} // namespace tye
