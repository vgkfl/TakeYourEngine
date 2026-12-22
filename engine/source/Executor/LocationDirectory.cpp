#include <Executor/include/coreOnly/tye/execution/LocationDirectory.hpp>
#include <Executor/include/coreOnly/tye/execution/ThreadLifetimeIdentity.hpp>
#include <common/include/coreOnly/tye/common/CheckedIdentity.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <system_error>
#include <utility>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <pthread.h>
#endif

namespace tye {
namespace {
std::atomic<location_test::SynchronizationHook> SynchronizationHook{nullptr};
template<class Body>
decltype(auto) AtLocationSynchronization(detail::LocationSynchronizationPoint point,
    std::mutex& mutex, Body&& body) {
    try {
        if (auto hook = SynchronizationHook.load(std::memory_order_acquire)) hook(point, &mutex);
        return std::forward<Body>(body)();
    } catch (const std::system_error&) {
        std::fputs("TYE fatal: Host Location synchronization failed.\n", stderr);
        std::abort();
    }
}
}
namespace detail {
std::unique_lock<std::mutex> LockLocationMutex(std::mutex& mutex, LocationSynchronizationPoint point) {
    return AtLocationSynchronization(point, mutex, [&] { return std::unique_lock(mutex); });
}
}
namespace location_test {
void SetSynchronizationHook(SynchronizationHook hook) noexcept {
    tye::SynchronizationHook.store(hook, std::memory_order_release);
}
}
namespace {
bool CreateThreadKey(std::uintptr_t* output) noexcept {
#if defined(_WIN32)
    const auto key = TlsAlloc();
    if (key == TLS_OUT_OF_INDEXES) return false;
#else
    pthread_key_t key;
    if (pthread_key_create(&key, nullptr) != 0) return false;
#endif
    static_assert(sizeof(key) <= sizeof(*output));
    *output = static_cast<std::uintptr_t>(key); return true;
}
void DestroyThreadKey(std::uintptr_t key) noexcept {
#if defined(_WIN32)
    TlsFree(static_cast<DWORD>(key));
#else
    pthread_key_delete(static_cast<pthread_key_t>(key));
#endif
}
std::uintptr_t ReadThreadKey(std::uintptr_t key) noexcept {
#if defined(_WIN32)
    return reinterpret_cast<std::uintptr_t>(TlsGetValue(static_cast<DWORD>(key)));
#else
    return reinterpret_cast<std::uintptr_t>(pthread_getspecific(static_cast<pthread_key_t>(key)));
#endif
}
bool WriteThreadKey(std::uintptr_t key, std::uintptr_t token) noexcept {
#if defined(_WIN32)
    return TlsSetValue(static_cast<DWORD>(key), reinterpret_cast<void*>(token)) != 0;
#else
    return pthread_setspecific(static_cast<pthread_key_t>(key), reinterpret_cast<void*>(token)) == 0;
#endif
}
const ThreadLifetimeIdentity::Storage NativeThreadStorage{
    CreateThreadKey, DestroyThreadKey, ReadThreadKey, WriteThreadKey};
} // namespace
ThreadLifetimeIdentity::ThreadLifetimeIdentity(std::uintptr_t limit, const Storage* storage) noexcept
    : _limit(limit), _storage(storage ? storage : &NativeThreadStorage) {
    _valid = limit && _storage->Create && _storage->Destroy && _storage->Read && _storage->Write &&
        _storage->Create(&_key);
}
ThreadLifetimeIdentity::~ThreadLifetimeIdentity() { if (_valid) _storage->Destroy(_key); }
std::uintptr_t ThreadLifetimeIdentity::Current() const noexcept {
    return _valid ? _storage->Read(_key) : 0;
}
std::uintptr_t ThreadLifetimeIdentity::AcquireCurrent() noexcept {
    if (!_valid) return 0;
    if (const auto current = Current()) return current;
    auto lock = detail::LockLocationMutex(_mutex, detail::LocationSynchronizationPoint::ThreadIdentityLock);
    if (!_next || _next > _limit) return 0;
    const auto token = TakeIdentity(_next); // burn even if OS storage rejects it
    if (!_storage->Write(_key, token)) return 0;
    return token;
}
namespace {
Result<void> Failure(const char* code) { return Result<void>::Failure(code, code); }
std::size_t KindIndex(LocationDirectory::LeaseKind kind) { return static_cast<std::size_t>(kind); }
}
struct LocationDirectory::State {
    explicit State(const ThreadLifetimeIdentity::Storage* storage)
        : ThreadIdentities(std::numeric_limits<std::uintptr_t>::max(), storage) {}
    struct WorkCell {
        std::shared_ptr<WorkTicket> Ticket;
        WorkTicket* Prepared = nullptr; // non-owning; ticket destructor returns this cell under Mutex
    };
    struct Slot {
        std::uint32_t Generation = 1;
        bool Live = false, OwnerCall = false, StopBegun = false, Finalizing = false, ReleaseAttempted = false;
        bool Collecting = false;
        bool DispatchFrame = false;
        std::uintptr_t Owner = 0;
        std::uint64_t Role = 0, MaxIdleNs = 0, Progress = 1, FailureRevision = 0;
        std::uint32_t Phase = TYE_LOCATION_READY, Health = TYE_LOCATION_HEALTHY;
        std::uint32_t WakeInFlight = 0, ServiceInFlight = 0;
        std::uint32_t QueueEntries = 0, CleanupEntries = 0;
        std::uint32_t Queued = 0, Running = 0, CleanupPending = 0, BusinessPending = 0;
        std::uint32_t Reserved = 0, ReservedBusiness = 0;
        std::uint32_t RetryCleanupPending = 0;
        std::array<std::uint32_t, 3> References{};
        TyeLocationServiceV1 Service{};
        std::weak_ptr<WorkTicket> WaitingFor; // exact target invocation, fixed before Accept
        WaitMode WaitingMode = WaitMode::TopLevel;
        std::shared_ptr<const void> Code;
        // Registration self-pin is NOT a business reference or stop prerequisite.
        std::shared_ptr<LocationDirectory> Self;
        BudgetReservation Budget;
        std::unique_ptr<WorkCell[]> QueueStorage;
        WorkTicket* ReadyHead = nullptr;
        WorkTicket* ReadyTail = nullptr;
    };
    std::shared_ptr<BudgetLedger> Ledger;
    BudgetReservation StorageBudget;
    std::uint64_t Provider;
    std::uint32_t Capacity;
    mutable std::mutex Mutex;
    std::condition_variable Condition;
    std::uint64_t NextWork = 1;
    std::uint64_t NextTransaction = 1;
    std::array<Slot, 64> Slots;
    ThreadLifetimeIdentity ThreadIdentities;
    Slot* Find(TyeAbiOpaqueHandle h) {
        if (h.Provider != Provider || h.Index >= Capacity || !h.Generation) return nullptr;
        auto& s = Slots[h.Index];
        return s.Live && s.Generation == h.Generation ? &s : nullptr;
    }
    static bool ReferencesEmpty(const Slot& s) {
        return !s.DispatchFrame && s.WaitingFor.expired() && !s.Collecting && !s.Reserved && !s.Queued && !s.Running && !s.CleanupPending && !s.BusinessPending &&
            std::all_of(s.References.begin(), s.References.end(), [](auto n) { return n == 0; });
    }
    static void Progressed(Slot& s) {
        if (!TryAdvanceIdentity(s.Progress)) s.Health = TYE_LOCATION_BLOCKED;
    }
    static void Failed(Slot& s) {
        Progressed(s); s.Health = TYE_LOCATION_BLOCKED; s.FailureRevision = s.Progress;
        CancelBusiness(s);
    }
    static void AppendReady(Slot& s, WorkTicket& ticket) noexcept {
        ticket._readyPrevious = s.ReadyTail;
        ticket._readyNext = nullptr;
        if (s.ReadyTail) s.ReadyTail->_readyNext = &ticket;
        else s.ReadyHead = &ticket;
        s.ReadyTail = &ticket;
    }
    static void RemoveReady(Slot& s, WorkTicket& ticket) noexcept {
        if (ticket._readyPrevious) ticket._readyPrevious->_readyNext = ticket._readyNext;
        else s.ReadyHead = ticket._readyNext;
        if (ticket._readyNext) ticket._readyNext->_readyPrevious = ticket._readyPrevious;
        else s.ReadyTail = ticket._readyPrevious;
        ticket._readyPrevious = ticket._readyNext = nullptr;
    }
    static void CancelBusiness(Slot& s) {
        for (std::uint32_t i = 0; i < s.QueueEntries; ++i) {
            const auto& t = s.QueueStorage[i].Ticket;
            if (!t || t->_kind != WorkKind::Business) continue;
            t->_cancel = true;
            if (t->_phase == WorkState::Accepted) {
                RemoveReady(s, *t);
                t->_phase = WorkState::Cancelled;
                --s.Queued;
            }
        }
    }
    static void ReleasePrepared(Slot& s, WorkTicket& t) {
        if (t._reservedCell >= s.QueueEntries || s.QueueStorage[t._reservedCell].Prepared != &t) return;
        s.QueueStorage[t._reservedCell].Prepared = nullptr;
        --s.Reserved; if (t._kind == WorkKind::Business) --s.ReservedBusiness;
        if (t._retryPending) { --s.RetryCleanupPending; t._retryPending = false; }
        t._reservedCell = UINT32_MAX;
    }
    static bool Terminal(const WorkTicket& ticket) {
        return ticket._phase == WorkState::Completed || ticket._phase == WorkState::Failed || ticket._phase == WorkState::Cancelled;
    }
    static bool ConflictsWithWait(const WorkTicket& work, const WorkTicket& waiting) {
        if (&work == &waiting) return false;
        if (work._transaction.Valid() && work._transaction == waiting._transaction) return true;
        for (const auto& object : waiting._waitObjects) {
            if (work._object == object) return true;
            if (std::find(work._waitObjects.begin(), work._waitObjects.end(), object) != work._waitObjects.end()) return true;
        }
        return false;
    }
    // All edges are Host-visible: explicit operation predecessors, original
    // FIFO, and a transaction wait preventing access to its affected objects.
    // Independent A->B/B->A routing is not by itself a dependency cycle.
    const char* CheckWaitCycle(const WorkTicket& root, TyeAbiOpaqueHandle source, WaitMode mode) {
        std::array<const WorkTicket*, 64> visiting{}, complete{};
        std::size_t depth = 0, completed = 0;
        const char* failure = nullptr;
        const auto visit = [&](const auto& self, const WorkTicket* work) -> void {
            if (!work || failure || (Terminal(*work) && work->_dispatchCompleted)) return;
            if (std::find(visiting.begin(), visiting.begin() + depth, work) != visiting.begin() + depth) {
                failure = "location.wait_cycle"; return;
            }
            if (std::find(complete.begin(), complete.begin() + completed, work) != complete.begin() + completed) return;
            if (depth + completed == visiting.size()) { failure = "location.wait_dependency_capacity"; return; }
            visiting[depth++] = work;
            for (const auto& before : work->_before) self(self, before.get());
            const auto* slot = Find(work->_location);
            if (!slot) { failure = "location.stale"; --depth; return; }
            const WorkTicket* predecessor = nullptr;
            for (std::uint32_t i = 0; i != slot->QueueEntries; ++i) {
                const auto* other = slot->QueueStorage[i].Ticket.get();
                if (!other || other == work || Terminal(*other)) continue;
                if ((work->_phase == WorkState::Prepared || other->_sequence < work->_sequence) &&
                    (!predecessor || other->_sequence > predecessor->_sequence)) predecessor = other;
            }
            self(self, predecessor);
            if (mode == WaitMode::HostTransactionWait && source.Provider &&
                work->_location.Index == source.Index && work->_location.Generation == source.Generation) {
                if (ConflictsWithWait(*work, root)) self(self, &root);
            } else if (slot->WaitingMode == WaitMode::HostTransactionWait) {
                if (const auto waiting = slot->WaitingFor.lock(); waiting && ConflictsWithWait(*work, *waiting)) self(self, waiting.get());
            }
            --depth;
            if (!failure) complete[completed++] = work;
        };
        visit(visit, &root); return failure;
    }
};

std::uint64_t LocationDirectory::NowNs() noexcept {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}
LocationDirectory::LocationDirectory(std::unique_ptr<State> state) : _state(std::move(state)) {}
LocationDirectory::~LocationDirectory() = default; // Live registrations retain Self until owner release.
bool LocationDirectory::UsesHostCustody(const std::shared_ptr<BudgetLedger>& ledger,
    const std::shared_ptr<const void>& code) const noexcept {
    const auto sameOwner = [](const auto& left, const auto& right) {
        return !left.owner_before(right) && !right.owner_before(left);
    };
    return ledger && code && ledger.get() == _state->Ledger.get() &&
        sameOwner(ledger, _state->Ledger) && _implementationCode &&
        code.get() == _implementationCode.get() &&
        sameOwner(code, _implementationCode);
}

Result<BudgetReservation> LocationDirectory::ReserveHostStorage(std::size_t bytes, BudgetAdmissionCategory category) {
    BudgetReservationRequest request;
    request.Subsystem = BudgetSubsystem::Runtime; request.ValueKind = BudgetValueKind::Known;
    request.Category = category;
    request.Bytes = bytes; request.Owner = {TYE_LOCATION_HOST_ID, _state->Provider, 1};
    return _state->Ledger->Reserve(request);
}

Result<LocationDirectory::TransactionIdentity> LocationDirectory::AllocateTransactionIdentity() {
    auto lock = detail::LockLocationMutex(_state->Mutex);
    if (!_state->NextTransaction)
        return Result<TransactionIdentity>::Failure("location.transaction_identity_exhausted", "Host transaction identities do not wrap or recycle.");
    return Result<TransactionIdentity>::Success({_state->Provider, TakeIdentity(_state->NextTransaction), 1});
}

Result<std::shared_ptr<LocationDirectory>> LocationDirectory::Create(
    std::uint64_t provider, std::shared_ptr<BudgetLedger> ledger, std::uint32_t capacity,
    const ThreadLifetimeIdentity::Storage* threadStorage,
    std::shared_ptr<const void> implementationCode, const HostCodeOwnerFactory* ownerFactory) {
    if (!provider || !ledger || !capacity || capacity > 64 ||
        (static_cast<bool>(implementationCode) != (ownerFactory != nullptr)) ||
        (ownerFactory && (!ownerFactory->StorageBytes || !ownerFactory->Create)))
        return Result<std::shared_ptr<LocationDirectory>>::Failure("location.directory_invalid", "Invalid directory input.");
    BudgetReservationRequest request;
    request.Subsystem = BudgetSubsystem::Runtime; request.ValueKind = BudgetValueKind::Known;
    request.Bytes = sizeof(State) + sizeof(LocationDirectory);
    request.Owner = {TYE_LOCATION_HOST_ID, provider, 1};
    auto reserved = ledger->Reserve(request);
    if (!reserved) return Result<std::shared_ptr<LocationDirectory>>::Failure(reserved.GetError());
    try {
        auto state = std::make_unique<State>(threadStorage);
        if (!state->ThreadIdentities.IsValid())
            return Result<std::shared_ptr<LocationDirectory>>::Failure("location.thread_identity_unavailable", "Host thread identity storage unavailable.");
        state->Ledger = std::move(ledger); state->Provider = provider; state->Capacity = capacity;
        state->StorageBudget = std::move(reserved).Value();
        auto committed = state->StorageBudget.Commit();
        if (!committed) return Result<std::shared_ptr<LocationDirectory>>::Failure(committed.GetError());
        auto result = std::shared_ptr<LocationDirectory>(new LocationDirectory(std::move(state)));
        result->_implementationCode = implementationCode; result->_ownerFactory = ownerFactory;
        if (ownerFactory) {
            auto charge = result->ReserveHostStorage(ownerFactory->StorageBytes);
            if (!charge) return Result<std::shared_ptr<LocationDirectory>>::Failure(charge.GetError());
            auto committedOwner = charge.Value().Commit();
            if (!committedOwner) return Result<std::shared_ptr<LocationDirectory>>::Failure(committedOwner.GetError());
            auto owner = ownerFactory->Create(result, implementationCode, std::move(charge).Value());
            if (!owner) return Result<std::shared_ptr<LocationDirectory>>::Failure("location.owner_unavailable", "Resident Host owner unavailable.");
            result = std::shared_ptr<LocationDirectory>(std::move(owner), result.get());
        }
        result->_owner = result;
        return Result<std::shared_ptr<LocationDirectory>>::Success(std::move(result));
    } catch (...) {
        return Result<std::shared_ptr<LocationDirectory>>::Failure("location.allocation_failed", "Directory allocation failed.");
    }
}

Result<TyeAbiOpaqueHandle> LocationDirectory::RegisterCurrent(const TyeLocationRegistrationV1& r,
    std::shared_ptr<const void> code) {
    if (!TyeValidateLocationRegistrationV1(&r) || !code || r.QueueBytes > SIZE_MAX ||
        r.QueueEntries > r.QueueBytes / sizeof(State::WorkCell))
        return Result<TyeAbiOpaqueHandle>::Failure("location.registration_invalid", "Invalid service registration.");
    // Temporary budget/storage remains caller-neutral until the locked transfer.
    BudgetReservationRequest request;
    request.Subsystem = BudgetSubsystem::Runtime; request.ValueKind = BudgetValueKind::Known;
    request.Bytes = r.QueueBytes; request.Owner = {TYE_LOCATION_SERVICE_ID, _state->Provider, r.RoleId};
    auto reservation = _state->Ledger->Reserve(request);
    if (!reservation) return Result<TyeAbiOpaqueHandle>::Failure(reservation.GetError());
    try {
        // Declared queue charge is a hard ceiling; the real bounded cell array
        // lives under that reservation, not in a second unaccounted registry.
        auto storage = std::make_unique<State::WorkCell[]>(r.QueueEntries);
        auto self = _owner.lock();
        const auto owner = _state->ThreadIdentities.AcquireCurrent();
        if (!owner)
            return Result<TyeAbiOpaqueHandle>::Failure("location.thread_identity_unavailable", "Host thread identity exhausted or unavailable.");
        auto lock = detail::LockLocationMutex(_state->Mutex);
        std::uint32_t free = _state->Capacity;
        for (std::uint32_t i = 0; i < _state->Capacity; ++i) {
            const auto& s = _state->Slots[i];
            if (s.Live && (s.Role == r.RoleId || s.Owner == owner))
                return Result<TyeAbiOpaqueHandle>::Failure("location.registration_conflict", "Role or owner already registered.");
            if (!s.Live && s.Generation && free == _state->Capacity) free = i;
        }
        if (free == _state->Capacity)
            return Result<TyeAbiOpaqueHandle>::Failure("location.capacity", "Location directory is full.");
        auto committed = reservation.Value().Commit();
        if (!committed) return Result<TyeAbiOpaqueHandle>::Failure(committed.GetError());
        auto& s = _state->Slots[free];
        s.Owner = owner; s.Role = r.RoleId; s.MaxIdleNs = r.MaxIdleSliceNs;
        s.QueueEntries = r.QueueEntries; s.CleanupEntries = r.CleanupEntries;
        s.Service = r.Service; s.Code = std::move(code); s.Self = std::move(self);
        s.Budget = std::move(reservation).Value(); s.QueueStorage = std::move(storage);
        s.Live = true;
        return Result<TyeAbiOpaqueHandle>::Success({free, s.Generation, _state->Provider});
    } catch (...) {
        return Result<TyeAbiOpaqueHandle>::Failure("location.allocation_failed", "Registration allocation failed before transfer.");
    }
}

LocationDirectory::WorkTicket::~WorkTicket() {
    if (_directory && _reservedCell != UINT32_MAX) _directory->ReleasePreparedCapacity(*this);
}

void LocationDirectory::ReleasePreparedCapacity(WorkTicket& t) noexcept {
    {
        auto lock = detail::LockLocationMutex(_state->Mutex);
        auto* s = _state->Find(t._location);
        if (!s) return;
        State::ReleasePrepared(*s, t); State::Progressed(*s); _state->Condition.notify_all();
    }
    try { static_cast<void>(Wake(t._location)); } catch (...) {}
}

Result<void> LocationDirectory::ReserveWorkCapacity(const std::shared_ptr<WorkTicket>& t) {
    if (!t || t->_directory.get() != this) return Failure("location.work_identity");
    auto lock = detail::LockLocationMutex(_state->Mutex);
    auto* s = _state->Find(t->_location);
    if (!s || t->_phase != WorkState::Prepared || s->Finalizing || s->StopBegun ||
        s->Phase == TYE_LOCATION_EXITED || s->Progress == UINT64_MAX || !_state->NextWork ||
        (t->_kind == WorkKind::Business && (s->Phase != TYE_LOCATION_READY || s->Health != TYE_LOCATION_HEALTHY)))
        return Failure("location.work_closed");
    if (t->_reservedCell != UINT32_MAX) return Result<void>::Success();
    if (t->_kind == WorkKind::Business && s->BusinessPending + s->ReservedBusiness >= s->QueueEntries - s->CleanupEntries)
        return Failure("location.work_capacity");
    std::uint32_t i = 0;
    while (i < s->QueueEntries && (s->QueueStorage[i].Ticket || s->QueueStorage[i].Prepared)) ++i;
    if (i == s->QueueEntries) return Failure("location.work_capacity");
    s->QueueStorage[i].Prepared = t.get(); t->_reservedCell = i;
    ++s->Reserved; if (t->_kind == WorkKind::Business) ++s->ReservedBusiness;
    State::Progressed(*s); _state->Condition.notify_all();
    return Result<void>::Success();
}

Result<std::shared_ptr<LocationDirectory::WorkTicket>> LocationDirectory::PrepareWork(
    std::shared_ptr<Lease> object, WorkKind kind, std::shared_ptr<const void> code,
    std::shared_ptr<void> objectValue, std::shared_ptr<Lease> invocation, BudgetAdmissionCategory budgetCategory) {
    using Output = Result<std::shared_ptr<WorkTicket>>;
    if (!object || object->_directory.get() != this || object->_kind != LeaseKind::Object ||
        !object->_armed || !code || (kind != WorkKind::Business && kind != WorkKind::Cleanup))
        return Output::Failure("location.work_input", "Original object lease and code owner required.");
    if (static_cast<bool>(objectValue) != static_cast<bool>(invocation) ||
        (invocation && (invocation->_directory.get() != this || !invocation->_armed ||
            invocation->_kind != LeaseKind::Invocation || invocation->_location.Provider != object->_location.Provider ||
            invocation->_location.Index != object->_location.Index || invocation->_location.Generation != object->_location.Generation)))
        return Output::Failure("location.work_invocation", "Value and invocation must belong to the exact object location.");
    auto charge = ReserveHostStorage(sizeof(WorkTicket), budgetCategory);
    if (!charge) return Output::Failure(charge.GetError());
    try {
        auto ticket = std::shared_ptr<WorkTicket>(new WorkTicket);
        ticket->_directory = _owner.lock(); ticket->_location = object->_location;
        ticket->_object = std::move(object); ticket->_code = std::move(code); ticket->_kind = kind;
        ticket->_budgetCategory = budgetCategory;
        ticket->_objectValue = std::move(objectValue); ticket->_invocation = std::move(invocation);
        auto committed = charge.Value().Commit();
        if (!committed) return Output::Failure(committed.GetError());
        ticket->_budget = std::move(charge).Value();
        if (_ownerFactory) {
            auto outer = ReserveHostStorage(_ownerFactory->StorageBytes, budgetCategory);
            if (!outer) return Output::Failure(outer.GetError());
            auto done = outer.Value().Commit();
            if (!done) return Output::Failure(done.GetError());
            auto joint = _ownerFactory->Create(ticket, _implementationCode, std::move(outer).Value());
            if (!joint) return Output::Failure("location.owner_unavailable", "Resident ticket owner unavailable.");
            ticket = std::shared_ptr<WorkTicket>(std::move(joint), ticket.get());
        }
        auto lock = detail::LockLocationMutex(_state->Mutex);
        auto* s = _state->Find(ticket->_location);
        if (!s || s->Finalizing || s->StopBegun || s->Phase == TYE_LOCATION_EXITED ||
            (kind == WorkKind::Business && (s->Phase != TYE_LOCATION_READY || s->Health != TYE_LOCATION_HEALTHY)))
            return Output::Failure("location.work_closed", "Location work admission closed.");
        return Output::Success(std::move(ticket));
    } catch (...) { return Output::Failure("location.work_allocation", "Ticket preparation failed before admission."); }
}

bool LocationDirectory::MatchesWorkObject(const std::shared_ptr<WorkTicket>& ticket,
    const std::shared_ptr<Lease>& object) const {
    auto lock = detail::LockLocationMutex(_state->Mutex);
    return ticket && ticket->_directory.get() == this && ticket->_object == object;
}
bool LocationDirectory::HasInvocationWorkFor(const std::shared_ptr<Lease>& object) const {
    if (!object || object->_directory.get() != this) return false;
    auto lock = detail::LockLocationMutex(_state->Mutex);
    const auto* slot = _state->Find(object->_location);
    if (!slot) return false;
    for (std::uint32_t i = 0; i < slot->QueueEntries; ++i) {
        const auto& cell = slot->QueueStorage[i];
        const auto* ticket = cell.Ticket ? cell.Ticket.get() : cell.Prepared;
        if (ticket && ticket->_invocation && ticket->_object == object) return true;
    }
    return false;
}

Result<void> LocationDirectory::AttachDispatch(const std::shared_ptr<WorkTicket>& ticket,
    std::shared_ptr<HostDispatch> dispatch, BudgetReservation storage) {
    return AttachDispatch(ticket, std::move(dispatch), std::move(storage), {});
}
Result<void> LocationDirectory::AttachDispatch(const std::shared_ptr<WorkTicket>& ticket,
    std::shared_ptr<HostDispatch> dispatch, BudgetReservation storage, const DispatchDependencies& dependencies) {
    if (!ticket || ticket->_directory.get() != this || !dispatch || !storage.Bytes() ||
        storage.Request().Category != ticket->_budgetCategory)
        return Failure("location.dispatch_input");
    if (dependencies.Objects.size() > 64 || dependencies.Before.size() > 64 ||
        ((!dependencies.Objects.empty() || !dependencies.Before.empty()) && !dependencies.Transaction.Valid()))
        return Failure("location.dispatch_dependencies");
    for (const auto& object : dependencies.Objects)
        if (!object || object->_directory.get() != this || object->_kind != LeaseKind::Object || !object->_armed)
            return Failure("location.dispatch_dependencies");
    for (const auto& before : dependencies.Before)
        if (!before || before->_directory.get() != this || before == ticket)
            return Failure("location.dispatch_dependencies");
    std::vector<std::shared_ptr<Lease>> objects;
    std::vector<std::shared_ptr<WorkTicket>> predecessors;
    std::shared_ptr<BudgetReservation> jointStorage;
    if (!dependencies.Objects.empty() || !dependencies.Before.empty()) {
        const auto bytes = (dependencies.Objects.size() + dependencies.Before.size()) * sizeof(std::shared_ptr<void>) +
            sizeof(BudgetReservation) + 64;
        if (bytes > std::numeric_limits<std::uint64_t>::max() - storage.Bytes())
            return Failure("location.dispatch_dependencies");
        // A shared reservation follows both the payload and dependency pins,
        // including failed/cancelled history after dispatch has detached. This
        // cold dependency path consumes one ledger slot, not one per vector.
        auto resized = storage.Resize(storage.Bytes() + bytes);
        if (!resized) return resized;
        try {
            objects.assign(dependencies.Objects.begin(), dependencies.Objects.end());
            predecessors.assign(dependencies.Before.begin(), dependencies.Before.end());
        } catch (...) { return Failure("location.allocation_failed"); }
    }
    auto committed = storage.Commit();
    if (!committed) return committed;
    if (!objects.empty() || !predecessors.empty()) {
        try { jointStorage = std::make_shared<BudgetReservation>(std::move(storage)); }
        catch (...) { return Failure("location.allocation_failed"); }
    }
    auto lock = detail::LockLocationMutex(_state->Mutex);
    if (ticket->_phase != WorkState::Prepared || ticket->_dispatch)
        return Failure("location.dispatch_phase");
    // Prevent strong predecessor ownership from forming a reference cycle,
    // even while a caller is still preparing later records in the same plan.
    std::array<const WorkTicket*, 64> seen{};
    std::size_t seenCount = 0;
    const auto acyclic = [&](const auto& self, const WorkTicket* value) -> bool {
        if (value == ticket.get()) return false;
        if (std::find(seen.begin(), seen.begin() + seenCount, value) != seen.begin() + seenCount) return true;
        if (seenCount == seen.size()) return false;
        seen[seenCount++] = value;
        for (const auto& before : value->_before) if (!self(self, before.get())) return false;
        return true;
    };
    for (const auto& before : predecessors) if (!acyclic(acyclic, before.get())) return Failure("location.dispatch_dependency_cycle");
    bool unattached = false;
    if (!dispatch->_attached.compare_exchange_strong(unattached, true)) return Failure("location.dispatch_already_attached");
    dispatch->_storage = std::move(storage);
    dispatch->_jointStorage = jointStorage;
    ticket->_transaction = dependencies.Transaction;
    ticket->_waitObjects.swap(objects); ticket->_before.swap(predecessors);
    ticket->_dependencyBudget = std::move(jointStorage);
    ticket->_dispatch = std::move(dispatch);
    ticket->_dispatchCompleted = false;
    return Result<void>::Success();
}

Result<void> LocationDirectory::DispatchAndWait(std::shared_ptr<WorkTicket> ticket,
    WaitMode mode, std::uint64_t deadline) {
    if (!ticket || ticket->_directory.get() != this || deadline <= NowNs() ||
        (mode != WaitMode::TopLevel && mode != WaitMode::HostTransactionWait))
        return Failure("location.wait_permissions");
    TyeAbiOpaqueHandle source{};
    {
        auto lock = detail::LockLocationMutex(_state->Mutex);
        if (ticket->_phase != WorkState::Prepared || !ticket->_dispatch || !_state->Find(ticket->_location))
            return Failure("location.dispatch_phase");
        if (mode == WaitMode::HostTransactionWait && (!ticket->_transaction.Valid() || ticket->_waitObjects.empty()))
            return Failure("location.wait_dependencies_required");
        const auto owner = _state->ThreadIdentities.Current();
        for (std::uint32_t i = 0; i < _state->Capacity; ++i) {
            auto& slot = _state->Slots[i];
            if (!slot.Live || !owner || slot.Owner != owner) continue;
            if (slot.OwnerCall || slot.Running || slot.DispatchFrame || !slot.WaitingFor.expired())
                return Failure("location.wait_reentrant");
            source = {i, slot.Generation, _state->Provider};
            if (const auto* failure = _state->CheckWaitCycle(*ticket, source, mode)) return Failure(failure);
            slot.WaitingFor = ticket;
            slot.WaitingMode = mode;
            break;
        }
        if (!source.Provider) if (const auto* failure = _state->CheckWaitCycle(*ticket, source, mode)) return Failure(failure);
    }
    struct EdgeRelease {
        State& StateRef; TyeAbiOpaqueHandle Source;
        ~EdgeRelease() {
            auto lock = detail::LockLocationMutex(StateRef.Mutex);
            if (auto* slot = StateRef.Find(Source)) { slot->WaitingFor.reset(); slot->WaitingMode = WaitMode::TopLevel; }
        }
    } release{*_state, source};
    auto accepted = AcceptWork(ticket);
    if (!accepted) return Result<void>::Failure(accepted.GetError());
    for (;;) {
        auto status = InspectWork(ticket);
        if (!status) return Result<void>::Failure(status.GetError());
        if (!status.Value().DispatchPending && status.Value().Phase == WorkState::Completed) return Result<void>::Success();
        if (!status.Value().DispatchPending && (status.Value().Phase == WorkState::Cancelled || status.Value().Phase == WorkState::Failed))
            return Failure("location.dispatch_failed");
        if (!status.Value().DispatchPending && status.Value().Phase == WorkState::Prepared && status.Value().RetryPending)
            return Failure("location.dispatch_retry_pending");
        if (NowNs() >= deadline) {
            static_cast<void>(CancelWork(ticket));
            return Failure("location.dispatch_pending_exit");
        }
        DriveCurrentOwner(std::min(deadline, NowNs() + 1000000));
        auto lock = detail::LockLocationMutex(_state->Mutex);
        AtLocationSynchronization(detail::LocationSynchronizationPoint::DispatchWait, *lock.mutex(), [&] {
            _state->Condition.wait_for(lock, std::chrono::milliseconds(1), [&] {
                return ticket->_dispatchCompleted && (ticket->_phase == WorkState::Completed || ticket->_phase == WorkState::Cancelled || ticket->_phase == WorkState::Failed);
            });
        });
    }
}

Result<std::uint64_t> LocationDirectory::AcceptWork(const std::shared_ptr<WorkTicket>& requested) {
    using Output = Result<std::uint64_t>;
    // Admission makes this work visible to its owner immediately. Completion
    // can reset the caller's original field before we even reach Wake, so the
    // complete admitting call must own its ticket rather than alias that field.
    const auto ticket = requested;
    if (!ticket || ticket->_directory.get() != this)
        return Output::Failure("location.work_identity", "Ticket belongs to another directory.");
    std::uint64_t sequence;
    {
        auto lock = detail::LockLocationMutex(_state->Mutex);
        auto* s = _state->Find(ticket->_location);
        if (ticket->_hasYielded && !ticket->_dispatchCompleted)
            return Output::Failure("location.work_attempt_pending", "The previous dispatch tail has not returned.");
        if (!s || ticket->_phase != WorkState::Prepared || s->Finalizing || s->StopBegun ||
            ticket->_cancel ||
            s->Phase == TYE_LOCATION_EXITED || !s->Progress || s->Progress == UINT64_MAX || !_state->NextWork ||
            (ticket->_kind == WorkKind::Business &&
                (s->Phase != TYE_LOCATION_READY || s->Health != TYE_LOCATION_HEALTHY)))
            return Output::Failure("location.work_closed", "Ticket cannot be admitted.");
        const bool reserved = ticket->_reservedCell != UINT32_MAX;
        if (!reserved && ticket->_kind == WorkKind::Business &&
            s->BusinessPending + s->ReservedBusiness >= s->QueueEntries - s->CleanupEntries)
            return Output::Failure("location.work_capacity", "Business cannot consume reserved cleanup capacity.");
        std::uint32_t index = reserved ? ticket->_reservedCell : 0;
        if (!reserved)
            while (index < s->QueueEntries && (s->QueueStorage[index].Ticket || s->QueueStorage[index].Prepared)) ++index;
        if (index == s->QueueEntries) return Output::Failure("location.work_capacity", "Location work queue is full.");
        if (reserved && (index >= s->QueueEntries || s->QueueStorage[index].Prepared != ticket.get()))
            return Output::Failure("location.work_identity", "Prepared capacity proof changed.");
        const bool hasWaiter = ticket->_dispatch && std::any_of(_state->Slots.begin(),
            _state->Slots.begin() + _state->Capacity, [](const auto& slot) { return !slot.WaitingFor.expired(); });
        if (ticket->_dispatch && (ticket->_transaction.Valid() || hasWaiter)) {
            if (const auto* failure = _state->CheckWaitCycle(*ticket, {}, WaitMode::TopLevel))
                return Output::Failure(failure, "Host-visible invocation/object/FIFO dependency cannot be admitted.");
        }
        // Nothing below this point can reject admission: the same reserved,
        // pinned record moves into the queue and receives its unique identity.
        sequence = TakeIdentity(_state->NextWork);
        if (reserved) State::ReleasePrepared(*s, *ticket);
        ticket->_sequence = sequence; ticket->_phase = WorkState::Accepted;
        if (ticket->_dispatch) ticket->_dispatchCompleted = false;
        ticket->_queueCell = index;
        s->QueueStorage[index].Ticket = ticket;
        State::AppendReady(*s, *ticket); ++s->Queued;
        if (ticket->_kind == WorkKind::Cleanup) ++s->CleanupPending; else ++s->BusinessPending;
        State::Progressed(*s); _state->Condition.notify_all();
    }
    // A failed wake changes health/cancellation, never the Accepted result.
    try { static_cast<void>(Wake(ticket->_location)); } catch (...) {}
    return Output::Success(sequence);
}

Result<LocationDirectory::WorkObservation> LocationDirectory::InspectWork(const std::shared_ptr<WorkTicket>& t) const {
    if (!t || t->_directory.get() != this)
        return Result<WorkObservation>::Failure("location.work_identity", "Ticket belongs to another directory.");
    auto lock = detail::LockLocationMutex(_state->Mutex);
    return Result<WorkObservation>::Success({t->_phase, t->_sequence, t->_cancel,
        t->_reservedCell != UINT32_MAX, t->_retryPending, !t->_dispatchCompleted});
}

void LocationDirectory::CollectCancelled(TyeAbiOpaqueHandle h) {
    // Records become terminal under the queue lock; pin/destructor work always
    // happens outside it. A terminal cell is not reusable until detached here.
    {
        auto lock = detail::LockLocationMutex(_state->Mutex);
        auto* s = _state->Find(h);
        if (!s || s->Collecting) return;
        s->Collecting = true;
    }
    for (;;) {
        std::shared_ptr<WorkTicket> retired;
        std::shared_ptr<HostDispatch> dispatch;
        std::shared_ptr<HostDispatch> cancellation;
        std::shared_ptr<const void> code;
        std::shared_ptr<Lease> object;
        std::shared_ptr<Lease> invocation;
        std::shared_ptr<void> value;
        {
            auto lock = detail::LockLocationMutex(_state->Mutex);
            auto* s = _state->Find(h);
            if (!s) return;
            for (std::uint32_t i = 0; i < s->QueueEntries; ++i) {
                auto& t = s->QueueStorage[i].Ticket;
                if (t && t->_cancel && t->_dispatch && !t->_cancellationNotified) {
                    t->_cancellationNotified = true;
                    cancellation = t->_dispatch;
                    break;
                }
                if (!t || t->_phase != WorkState::Cancelled) continue;
                retired = std::move(t);
                retired->_queueCell = UINT32_MAX;
                dispatch = std::move(retired->_dispatch);
                code = std::move(retired->_code); object = std::move(retired->_object);
                invocation = std::move(retired->_invocation); value = std::move(retired->_objectValue);
                if (retired->_kind == WorkKind::Cleanup) --s->CleanupPending; else --s->BusinessPending;
                State::Progressed(*s); _state->Condition.notify_all(); break;
            }
            if (!retired && !cancellation) { s->Collecting = false; _state->Condition.notify_all(); return; }
        }
        if (cancellation) { cancellation->RequestCancellation(); continue; }
        if (dispatch) dispatch->Complete(retired, false);
        dispatch.reset();
        value.reset(); invocation.reset(); object.reset(); code.reset(); // always outside Mutex
        { auto lock = detail::LockLocationMutex(_state->Mutex); retired->_dispatchCompleted = true; _state->Condition.notify_all(); }
    }
}

Result<void> LocationDirectory::CancelWork(const std::shared_ptr<WorkTicket>& requested) {
    // Cancellation and completion callbacks can clear the caller's holder.
    // Pin this exact ticket through callbacks, pin returns and collection.
    const auto t = requested;
    if (!t || t->_directory.get() != this) return Failure("location.work_identity");
    std::shared_ptr<const void> code;
    std::shared_ptr<Lease> object;
    std::shared_ptr<HostDispatch> dispatch;
    std::shared_ptr<HostDispatch> cancellation;
    std::shared_ptr<Lease> invocation;
    std::shared_ptr<void> value;
    bool notifyDispatch = false;
    {
        auto lock = detail::LockLocationMutex(_state->Mutex);
        if (t->_phase == WorkState::Prepared) {
            // Yield changes logical admission, not physical dispatch ownership.
            // The original frame finishes this attempt exactly once.
            if (t->_hasYielded && !t->_dispatchCompleted) {
                t->_cancel = true;
                if (!t->_cancellationNotified) { t->_cancellationNotified = true; cancellation = t->_dispatch; }
                _state->Condition.notify_all();
            } else {
                if (auto* s = _state->Find(t->_location)) {
                    State::ReleasePrepared(*s, *t); State::Progressed(*s); _state->Condition.notify_all();
                }
                t->_cancel = true; t->_phase = WorkState::Cancelled;
                notifyDispatch = !t->_dispatchCompleted;
                dispatch = std::move(t->_dispatch);
                if (!t->_cancellationNotified) { t->_cancellationNotified = true; cancellation = dispatch; }
                code = std::move(t->_code); object = std::move(t->_object);
                invocation = std::move(t->_invocation); value = std::move(t->_objectValue);
            }
        } else if (t->_phase == WorkState::Accepted || t->_phase == WorkState::Running) {
            auto* s = _state->Find(t->_location);
            if (!s) return Failure("location.stale");
            t->_cancel = true;
            if (t->_phase == WorkState::Accepted) {
                State::RemoveReady(*s, *t); t->_phase = WorkState::Cancelled; --s->Queued;
            }
            State::Progressed(*s); _state->Condition.notify_all();
        }
    }
    if (cancellation) cancellation->RequestCancellation();
    cancellation.reset();
    if (dispatch) {
        if (notifyDispatch) dispatch->Complete(t, false);
        dispatch.reset();
    }
    value.reset(); invocation.reset(); object.reset(); code.reset();
    if (notifyDispatch) {
        // The original prepared cancellation still owns these pin-return
        // frames after Complete. Publish its tail only after they return.
        auto lock = detail::LockLocationMutex(_state->Mutex);
        t->_dispatchCompleted = true; _state->Condition.notify_all();
    }
    CollectCancelled(t->_location);
    return Result<void>::Success();
}

Result<std::shared_ptr<LocationDirectory::WorkTicket>> LocationDirectory::ClaimWorkCurrent(
    TyeAbiOpaqueHandle h, const std::shared_ptr<WorkTicket>& expected) {
    using Output = Result<std::shared_ptr<WorkTicket>>;
    auto lock = detail::LockLocationMutex(_state->Mutex);
    auto* s = _state->Find(h);
    if (!s || s->Owner != _state->ThreadIdentities.Current() || s->OwnerCall || s->Running || s->DispatchFrame ||
        s->Finalizing || s->StopBegun || s->Health != TYE_LOCATION_HEALTHY || s->Phase == TYE_LOCATION_EXITED)
        return Output::Failure("location.work_claim_rejected", "Original non-reentrant owner required.");
    const auto selected = s->ReadyHead ? s->QueueStorage[s->ReadyHead->_queueCell].Ticket : nullptr;
    if (!selected) return Output::Failure("location.work_empty", "No ready work.");
    if (expected && selected != expected)
        return Output::Failure("location.work_not_next", "Another authorized owner operation precedes this ticket.");
    bool prerequisitePending = false;
    for (const auto& before : selected->_before) {
        if (before->_dispatchCompleted &&
            (before->_phase == WorkState::Failed || before->_phase == WorkState::Cancelled)) {
            // This original admitted successor can no longer run. Cancel via
            // the ordinary path so its completion and pin release remain
            // exactly once and outside the directory lock.
            lock.unlock();
            static_cast<void>(CancelWork(selected));
            return Output::Failure("location.work_prerequisite_failed", "The exact predecessor terminated without success; its queued successor was cancelled.");
        }
        if (before->_phase != WorkState::Completed || !before->_dispatchCompleted)
            prerequisitePending = true;
    }
    if (prerequisitePending)
        return Output::Failure("location.work_prerequisite_pending", "The exact operation predecessor has not completed successfully.");
    if (s->WaitingMode == WaitMode::HostTransactionWait) {
        if (const auto waiting = s->WaitingFor.lock(); waiting && State::ConflictsWithWait(*selected, *waiting))
            return Output::Failure("location.work_wait_dependency", "This operation touches objects retained by the current Host transaction wait.");
    }
    State::RemoveReady(*s, *selected);
    selected->_phase = WorkState::Running; --s->Queued; ++s->Running;
    State::Progressed(*s); _state->Condition.notify_all();
    return Output::Success(std::move(selected));
}

Result<void> LocationDirectory::FinishWorkCurrent(const std::shared_ptr<WorkTicket>& t, bool success,
    std::uint64_t expectedSequence) {
    if (!t || t->_directory.get() != this) return Failure("location.work_identity");
    std::shared_ptr<WorkTicket> retired;
    std::shared_ptr<const void> code;
    std::shared_ptr<Lease> object;
    std::shared_ptr<Lease> invocation;
    std::shared_ptr<void> value;
    {
        auto lock = detail::LockLocationMutex(_state->Mutex);
        auto* s = _state->Find(t->_location);
        if (!s || s->Owner != _state->ThreadIdentities.Current() || s->OwnerCall || t->_phase != WorkState::Running)
            return Failure("location.work_finish_rejected");
        if ((t->_hasYielded && !expectedSequence) || (expectedSequence && expectedSequence != t->_sequence))
            return Failure("location.work_attempt_mismatch");
        const auto index = t->_queueCell;
        if (index >= s->QueueEntries || s->QueueStorage[index].Ticket != t) return Failure("location.work_identity");
        t->_phase = t->_cancel ? WorkState::Cancelled : success ? WorkState::Completed : WorkState::Failed;
        retired = std::move(s->QueueStorage[index].Ticket); --s->Running;
        t->_queueCell = UINT32_MAX;
        if (t->_kind == WorkKind::Cleanup) --s->CleanupPending; else --s->BusinessPending;
        code = std::move(t->_code); object = std::move(t->_object);
        invocation = std::move(t->_invocation); value = std::move(t->_objectValue);
        State::Progressed(*s); _state->Condition.notify_all();
    }
    value.reset(); invocation.reset(); object.reset(); code.reset();
    return Result<void>::Success();
}

Result<void> LocationDirectory::YieldCleanupWorkCurrent(const std::shared_ptr<WorkTicket>& t,
    std::uint64_t expectedSequence) {
    if (!t || t->_directory.get() != this) return Failure("location.work_identity");
    std::shared_ptr<WorkTicket> queueOwner;
    {
        auto lock = detail::LockLocationMutex(_state->Mutex);
        auto* s = _state->Find(t->_location);
        if (!s || s->Owner != _state->ThreadIdentities.Current() || s->OwnerCall ||
            t->_phase != WorkState::Running || t->_kind != WorkKind::Cleanup || t->_cancel)
            return Failure("location.cleanup_yield_rejected");
        if (!expectedSequence || expectedSequence != t->_sequence)
            return Failure("location.work_attempt_mismatch");
        const auto index = t->_queueCell;
        if (index >= s->QueueEntries || s->QueueStorage[index].Ticket != t ||
            s->QueueStorage[index].Prepared || t->_reservedCell != UINT32_MAX)
            return Failure("location.work_identity");
        // No allocation, release/reacquire window, or new ticket. Running is a
        // physical observation, whereas RetryPending retains logical cleanup.
        queueOwner = std::move(s->QueueStorage[index].Ticket);
        t->_queueCell = UINT32_MAX;
        s->QueueStorage[index].Prepared = t.get();
        t->_reservedCell = index;
        t->_phase = WorkState::Prepared;
        t->_retryPending = true; t->_hasYielded = true;
        --s->Running; --s->CleanupPending; ++s->Reserved; ++s->RetryCleanupPending;
        State::Progressed(*s); _state->Condition.notify_all();
    }
    // Queue ownership can be the last owner: destruction and service Wake may
    // call back into this directory, so neither occurs under its mutex.
    try { static_cast<void>(Wake(t->_location)); } catch (...) {}
    return Result<void>::Success();
}

Result<std::uint64_t> LocationDirectory::WaitForProgress(TyeAbiOpaqueHandle h,
    std::uint64_t observed, std::uint64_t deadline) {
    using Output = Result<std::uint64_t>;
    if (deadline <= NowNs()) return Output::Failure("location.wait_deadline", "Future finite deadline required.");
    auto lock = detail::LockLocationMutex(_state->Mutex);
    auto* s = _state->Find(h);
    if (!s || (s->Owner == _state->ThreadIdentities.Current() && (s->OwnerCall || s->Running || s->DispatchFrame)))
        return Output::Failure("location.wait_rejected", "Stale location or recursive owner wait.");
    const auto now = NowNs();
    deadline = std::min(deadline, s->MaxIdleNs > UINT64_MAX - now ? UINT64_MAX : now + s->MaxIdleNs);
    // The Host deadline is already absolute in steady-clock nanoseconds.
    // Predicate wait_for would add a second "now" internally and can overflow
    // even after the relative interval is clamped to INT64_MAX.
    using WaitTime = std::chrono::time_point<std::chrono::steady_clock, std::chrono::nanoseconds>;
    const WaitTime until{std::chrono::nanoseconds(static_cast<std::chrono::nanoseconds::rep>(
        std::min<std::uint64_t>(deadline, INT64_MAX)))};
    AtLocationSynchronization(detail::LocationSynchronizationPoint::ProgressWait, *lock.mutex(), [&] {
        _state->Condition.wait_until(lock, until, [&] {
            const auto* current = _state->Find(h); return !current || current->Progress != observed;
        });
    });
    s = _state->Find(h);
    if (!s) return Output::Failure("location.stale", "Location identity changed while waiting.");
    return Output::Success(s->Progress);
}

LocationDirectory::Lease::Lease(std::shared_ptr<LocationDirectory> d, TyeAbiOpaqueHandle h, LeaseKind k)
    : _directory(std::move(d)), _location(h), _kind(k) {}
LocationDirectory::Lease::~Lease() { if (_armed) _directory->DropLease(_location, _kind); }
Result<std::shared_ptr<LocationDirectory::Lease>> LocationDirectory::Acquire(TyeAbiOpaqueHandle h, LeaseKind kind) {
    const auto index = KindIndex(kind);
    if (index >= 3) return Result<std::shared_ptr<Lease>>::Failure("location.lease_kind", "Invalid lease kind.");
    BudgetReservationRequest request;
    request.Subsystem = BudgetSubsystem::Runtime; request.ValueKind = BudgetValueKind::Known;
    request.Bytes = sizeof(Lease); request.Owner = {TYE_LOCATION_HOST_ID, h.Provider, h.Generation};
    auto budget = _state->Ledger->Reserve(request);
    if (!budget) return Result<std::shared_ptr<Lease>>::Failure(budget.GetError());
    auto lock = detail::LockLocationMutex(_state->Mutex);
    auto* s = _state->Find(h);
    if (!s || s->Phase != TYE_LOCATION_READY || s->Health != TYE_LOCATION_HEALTHY ||
        s->Finalizing || s->References[index] == UINT32_MAX)
        return Result<std::shared_ptr<Lease>>::Failure("location.admission_closed", "Location lease admission closed.");
    // Allocation must precede ref increment, but the last owner cannot be
    // destroyed while holding the directory lock on an allocation failure.
    try {
        auto result = std::shared_ptr<Lease>(new Lease(_owner.lock(), h, kind));
        if (_ownerFactory) {
            auto charge = ReserveHostStorage(_ownerFactory->StorageBytes);
            if (!charge) return Result<std::shared_ptr<Lease>>::Failure(charge.GetError());
            auto committedOwner = charge.Value().Commit();
            if (!committedOwner) return Result<std::shared_ptr<Lease>>::Failure(committedOwner.GetError());
            auto joint = _ownerFactory->Create(result, _implementationCode, std::move(charge).Value());
            if (!joint) return Result<std::shared_ptr<Lease>>::Failure("location.owner_unavailable", "Resident Host lease owner unavailable.");
            result = std::shared_ptr<Lease>(std::move(joint), result.get());
        }
        auto committed = budget.Value().Commit();
        if (!committed) return Result<std::shared_ptr<Lease>>::Failure(committed.GetError());
        result->_budget = std::move(budget).Value();
        ++s->References[index]; State::Progressed(*s);
        _state->Condition.notify_all();
        result->_armed = true;
        return Result<std::shared_ptr<Lease>>::Success(std::move(result));
    } catch (...) {
        return Result<std::shared_ptr<Lease>>::Failure("location.allocation_failed", "Lease allocation failed.");
    }
}
void LocationDirectory::DropLease(TyeAbiOpaqueHandle h, LeaseKind kind) noexcept {
    {
        auto lock = detail::LockLocationMutex(_state->Mutex);
        auto* s = _state->Find(h);
        if (!s || !s->References[KindIndex(kind)]) return;
        --s->References[KindIndex(kind)]; State::Progressed(*s);
        _state->Condition.notify_all();
    }
    try { static_cast<void>(Wake(h)); } catch (...) { /* physical lease is already returned */ }
}
Result<TyeLocationHealthV1> LocationDirectory::Inspect(TyeAbiOpaqueHandle h) const {
    auto lock = detail::LockLocationMutex(_state->Mutex);
    auto* s = _state->Find(h);
    if (!s) return Result<TyeLocationHealthV1>::Failure("location.stale", "Location identity is stale.");
    TyeLocationHealthV1 view{};
    view.StructSize = sizeof(view); view.Version = 1; view.ContractHash = TYE_LOCATION_HEALTH_HASH;
    view.State = s->Phase; view.Health = s->Health; view.ProgressRevision = s->Progress;
    view.LastWakeFailureRevision = s->FailureRevision; view.WakeInFlight = s->WakeInFlight;
    view.ServiceInFlight = s->ServiceInFlight;
    view.Queued = s->Queued; view.Running = s->Running;
    view.CleanupPending = s->CleanupPending + s->RetryCleanupPending;
    return Result<TyeLocationHealthV1>::Success(view);
}
bool LocationDirectory::IsCurrentOwner(TyeAbiOpaqueHandle h) const {
    auto lock = detail::LockLocationMutex(_state->Mutex);
    const auto* slot = _state->Find(h);
    return slot && slot->Owner == _state->ThreadIdentities.Current();
}
bool LocationDirectory::MatchesRole(TyeAbiOpaqueHandle h, std::uint64_t role) const {
    auto lock = detail::LockLocationMutex(_state->Mutex);
    const auto* slot = _state->Find(h);
    return slot && role && slot->Role == role;
}
Result<TyeAbiOpaqueHandle> LocationDirectory::FindReadyRole(std::uint64_t role) const {
    if (!role)
        return Result<TyeAbiOpaqueHandle>::Failure("location.role_invalid", "A nonzero declared role is required.");
    auto lock = detail::LockLocationMutex(_state->Mutex);
    for (std::uint32_t index = 0; index < _state->Capacity; ++index) {
        const auto& slot = _state->Slots[index];
        if (slot.Live && slot.Role == role && slot.Phase == TYE_LOCATION_READY &&
            slot.Health == TYE_LOCATION_HEALTHY && !slot.Finalizing)
            return Result<TyeAbiOpaqueHandle>::Success(
                TyeAbiOpaqueHandle{index, slot.Generation, _state->Provider});
    }
    return Result<TyeAbiOpaqueHandle>::Failure(
        "location.role_unavailable", "The declared Host role has no ready registration.");
}
Result<void> LocationDirectory::Wake(TyeAbiOpaqueHandle h) {
    TyeLocationServiceV1 service;
    std::shared_ptr<const void> code;
    {
        auto lock = detail::LockLocationMutex(_state->Mutex);
        auto* s = _state->Find(h);
        if (!s || s->Finalizing || s->WakeInFlight == UINT32_MAX || s->ServiceInFlight == UINT32_MAX)
            return Failure("location.wake_closed");
        ++s->WakeInFlight; ++s->ServiceInFlight;
        service = s->Service; code = s->Code;
    }
    TyeAbiModuleError error{};
    bool success = false;
    try { success = service.Wake(service.Header.Context, &error) != 0; } catch (...) {}
    {
        auto lock = detail::LockLocationMutex(_state->Mutex);
        auto& s = *_state->Find(h); // in-flight reference prohibits unregister
        --s.WakeInFlight; --s.ServiceInFlight;
        if (!success) State::Failed(s);
        _state->Condition.notify_all();
    }
    if (!success) CollectCancelled(h);
    return success ? Result<void>::Success() : Failure("location.wake_failed");
}
Result<void> LocationDirectory::RequestClose(TyeAbiOpaqueHandle h) {
    {
        auto lock = detail::LockLocationMutex(_state->Mutex);
        auto* s = _state->Find(h);
        if (!s) return Failure("location.stale");
        if (s->Phase == TYE_LOCATION_READY) {
            s->Phase = TYE_LOCATION_CLOSING; State::CancelBusiness(*s); State::Progressed(*s);
            _state->Condition.notify_all();
        }
    }
    CollectCancelled(h);
    // Close has already linearized; wake failure is separately observable.
    static_cast<void>(Wake(h));
    return Result<void>::Success();
}

Result<TyeLocationDriveReportV1> LocationDirectory::Drive(TyeAbiOpaqueHandle h, const TyeLocationDriveRequestV1& r) {
    if (!TyeValidateLocationDriveRequestV1(&r, NowNs()))
        return Result<TyeLocationDriveReportV1>::Failure("location.drive_invalid", "Invalid bounded drive request.");
    TyeLocationServiceV1 service;
    std::shared_ptr<const void> code;
    std::uint64_t deadline;
    bool stopping = false, begin = false;
    {
        auto lock = detail::LockLocationMutex(_state->Mutex);
        auto* s = _state->Find(h);
        if (!s || s->Owner != _state->ThreadIdentities.Current() || s->OwnerCall || s->Running || s->DispatchFrame || s->Finalizing ||
            s->Health != TYE_LOCATION_HEALTHY || s->Phase == TYE_LOCATION_EXITED || s->ServiceInFlight == UINT32_MAX)
            return Result<TyeLocationDriveReportV1>::Failure("location.drive_rejected", "Owner drive unavailable or reentrant.");
        s->OwnerCall = true; ++s->ServiceInFlight; service = s->Service; code = s->Code;
        const auto now = NowNs();
        deadline = std::min(r.DeadlineNs, s->MaxIdleNs > UINT64_MAX - now ? UINT64_MAX : now + s->MaxIdleNs);
        stopping = s->Phase == TYE_LOCATION_CLOSING && State::ReferencesEmpty(*s);
        begin = stopping && !s->StopBegun;
    }
    TyeAbiModuleError error{};
    std::uint32_t events = 0, exited = 0;
    bool success = false, begun = false;
    try {
        success = service.PollEvents(service.Header.Context, r.MaxEvents, deadline, &events, &error) != 0 && events <= r.MaxEvents;
        if (success && begin) { begun = service.BeginStop(service.Header.Context, &error) != 0; success = begun; }
        if (success && stopping) success = service.PollExited(service.Header.Context, &exited, &error) != 0 && exited <= 1;
    } catch (...) { success = false; }
    TyeLocationDriveReportV1 report{};
    {
        auto lock = detail::LockLocationMutex(_state->Mutex);
        auto& s = *_state->Find(h);
        s.OwnerCall = false; --s.ServiceInFlight;
        if (begun) s.StopBegun = true;
        if (success) { if (exited) s.Phase = TYE_LOCATION_EXITED; if (events || exited || begun) State::Progressed(s); }
        else State::Failed(s);
        report.StructSize = sizeof(report); report.Version = 1; report.ContractHash = TYE_LOCATION_DRIVE_REPORT_HASH;
        report.Events = events; report.State = s.Phase; report.Health = s.Health; report.ProgressRevision = s.Progress;
        _state->Condition.notify_all();
    }
    if (!success) CollectCancelled(h);
    if (!success) return Result<TyeLocationDriveReportV1>::Failure("location.service_failed", "Platform service failed; registration retained.");
    // Platform service frames have returned and OwnerCall is clear. Claim
    // retains the original Running guard throughout each actual Host dispatch.
    for (std::uint32_t count = 0; count < r.MaxCallbacks && NowNs() < r.DeadlineNs; ++count) {
        std::shared_ptr<WorkTicket> ticket;
        bool hasDispatch = false;
        {
            auto lock = detail::LockLocationMutex(_state->Mutex);
            const auto* s = _state->Find(h);
            if (!s) break;
            if (s->ReadyHead) ticket = s->QueueStorage[s->ReadyHead->_queueCell].Ticket;
            if (ticket) hasDispatch = static_cast<bool>(ticket->_dispatch);
        }
        // A lifecycle ticket with an explicit caller keeps its original FIFO
        // authority. Never skip it to enter a later callback.
        if (!ticket || !hasDispatch) break;
        if (!DispatchWorkCurrent(ticket)) {
            const auto observed = InspectWork(ticket);
            // Cancellation consumes this bounded service turn, not a callback.
            // A failed dependency must not permanently block unrelated FIFO
            // work, nor permit skipping a still-live predecessor.
            if (observed && observed.Value().Phase == WorkState::Cancelled &&
                !observed.Value().DispatchPending) continue;
            break;
        }
        ++report.Callbacks;
    }
    if (auto current = Inspect(h)) {
        report.State = current.Value().State; report.Health = current.Value().Health;
        report.ProgressRevision = current.Value().ProgressRevision;
    }
    return Result<TyeLocationDriveReportV1>::Success(report);
}
Result<void> LocationDirectory::DispatchWorkCurrent(std::shared_ptr<WorkTicket> ticket) {
    std::shared_ptr<HostDispatch> dispatch;
    {
        auto lock = detail::LockLocationMutex(_state->Mutex);
        if (!ticket || ticket->_directory.get() != this || !ticket->_dispatch)
            return Failure("location.dispatch_input");
        dispatch = ticket->_dispatch;
    }
    auto claimed = ClaimWorkCurrent(ticket->_location, ticket);
    if (!claimed) return Result<void>::Failure(claimed.GetError());
    { auto lock = detail::LockLocationMutex(_state->Mutex); _state->Find(ticket->_location)->DispatchFrame = true; }
    const bool ran = dispatch->Run(ticket);
    auto observed = InspectWork(ticket);
    if (observed && observed.Value().Phase == WorkState::Running)
        static_cast<void>(FinishWorkCurrent(ticket, ran, observed.Value().Sequence));
    observed = InspectWork(ticket);
    if (!observed || observed.Value().Phase == WorkState::Running) {
        auto lock = detail::LockLocationMutex(_state->Mutex); _state->Find(ticket->_location)->DispatchFrame = false;
        return Failure("location.dispatch_pending_exit");
    }
    bool releaseDependencies = false;
    {
        auto lock = detail::LockLocationMutex(_state->Mutex);
        // A yielded cleanup retains its original payload and prepaid storage.
        // The transaction owner may re-admit that same ticket, without a new
        // callback allocation after ordinary admission has closed.
        if (ticket->_phase != WorkState::Prepared || !ticket->_retryPending)
            ticket->_dispatch.reset(); // local dispatch pins the payload
        releaseDependencies = ticket->_phase == WorkState::Completed &&
            (!ticket->_waitObjects.empty() || !ticket->_before.empty());
    }
    dispatch->Complete(ticket, true);
    dispatch.reset();
    // Success no longer needs predecessor/affected-object ownership. Remove
    // those strong edges before publishing physical completion, outside-lock
    // destruction included. Failed/cancelled history and yielded cleanup keep
    // the original strong-cycle check; terminal state alone never prunes it.
    if (releaseDependencies) {
        std::shared_ptr<BudgetReservation> completedDependencies;
        std::vector<std::shared_ptr<Lease>> completedObjects;
        std::vector<std::shared_ptr<WorkTicket>> completedBefore;
        { auto lock = detail::LockLocationMutex(_state->Mutex);
          if (ticket->_phase == WorkState::Completed) {
              completedObjects.swap(ticket->_waitObjects);
              completedBefore.swap(ticket->_before);
              std::swap(completedDependencies, ticket->_dependencyBudget);
          } }
        // Containers/pins are destroyed before their reservation is refunded.
    }
    bool cancelYielded = false;
    { auto lock = detail::LockLocationMutex(_state->Mutex);
      ticket->_dispatchCompleted = true;
      cancelYielded = ticket->_phase == WorkState::Prepared && ticket->_retryPending && ticket->_cancel;
      _state->Find(ticket->_location)->DispatchFrame = false; _state->Condition.notify_all(); }
    if (cancelYielded) static_cast<void>(CancelWork(ticket));
    return Result<void>::Success();
}
void LocationDirectory::DriveCurrentOwner(std::uint64_t deadline, std::uint32_t maxCallbacks) {
    TyeAbiOpaqueHandle location{};
    {
        auto lock = detail::LockLocationMutex(_state->Mutex);
        const auto owner = _state->ThreadIdentities.Current();
        if (!owner) return;
        for (std::uint32_t i = 0; i < _state->Capacity; ++i) {
            const auto& slot = _state->Slots[i];
            if (slot.Live && slot.Owner == owner && !slot.OwnerCall && !slot.Running && !slot.DispatchFrame) {
                location = {i, slot.Generation, _state->Provider}; break;
            }
        }
    }
    if (!location.Provider || deadline <= NowNs()) return;
    TyeLocationDriveRequestV1 request{sizeof(request), 1, TYE_LOCATION_DRIVE_REQUEST_HASH,
        maxCallbacks, 1, 0, 0, deadline};
    static_cast<void>(Drive(location, request));
}
bool LocationDirectory::OwnsServiceCurrent() const noexcept {
    auto lock = detail::LockLocationMutex(_state->Mutex);
    const auto owner = _state->ThreadIdentities.Current();
    if (!owner) return false;
    for (std::uint32_t index = 0; index < _state->Capacity; ++index) {
        const auto& slot = _state->Slots[index];
        if (slot.Live && slot.Owner == owner) return true;
    }
    return false;
}
Result<void> LocationDirectory::ResumeCurrent(TyeAbiOpaqueHandle h, const TyeLocationResumeRequestV1& r) {
    if (!TyeValidateLocationResumeRequestV1(&r, NowNs())) return Failure("location.resume_invalid");
    TyeLocationServiceV1 service;
    std::shared_ptr<const void> code;
    {
        auto lock = detail::LockLocationMutex(_state->Mutex);
        auto* s = _state->Find(h);
        if (!s || s->Owner != _state->ThreadIdentities.Current() || s->OwnerCall || s->Running || s->DispatchFrame || s->Finalizing ||
            s->Health != TYE_LOCATION_BLOCKED || s->FailureRevision != r.ExpectedFailureRevision ||
            s->Progress == UINT64_MAX || s->ServiceInFlight == UINT32_MAX)
            return Failure("location.resume_rejected");
        s->OwnerCall = true; ++s->ServiceInFlight; service = s->Service; code = s->Code;
    }
    TyeAbiModuleError error{};
    std::uint64_t echo = 0;
    bool success = false;
    try { success = service.Probe(service.Header.Context, r.ProbeNonce, r.DeadlineNs, &echo, &error) != 0; } catch (...) {}
    {
        auto lock = detail::LockLocationMutex(_state->Mutex);
        auto& s = *_state->Find(h); s.OwnerCall = false; --s.ServiceInFlight;
        success = success && TyeValidateLocationResumeEvidenceV1(&r, s.FailureRevision, echo, NowNs());
        if (success) { s.Health = TYE_LOCATION_HEALTHY; State::Progressed(s); }
        _state->Condition.notify_all();
    }
    return success ? Result<void>::Success() : Failure("location.resume_failed");
}
Result<void> LocationDirectory::Unregister(TyeAbiOpaqueHandle h) {
    const auto finalizer = _owner.lock(); // includes resident Host implementation-code owner
    TyeLocationServiceV1 service;
    std::shared_ptr<const void> code;
    {
        auto lock = detail::LockLocationMutex(_state->Mutex);
        auto* s = _state->Find(h);
        if (!s || s->Owner != _state->ThreadIdentities.Current() || s->Phase != TYE_LOCATION_EXITED ||
            s->OwnerCall || !State::ReferencesEmpty(*s)) return Failure("location.unregister_rejected");
        s->Finalizing = true; // closes concurrent Wake admission before checking in-flight calls
        if (s->ServiceInFlight) return Failure("location.service_inflight");
        if (s->ReleaseAttempted) return Failure("location.release_failed");
        s->ReleaseAttempted = true; service = s->Service; code = s->Code;
    }
    try { service.Release(service.Header.Context); }
    catch (...) { return Failure("location.release_failed"); } // retain code/root; never retry a partial Release
    State::Slot retired;
    {
        auto lock = detail::LockLocationMutex(_state->Mutex);
        auto& s = *_state->Find(h);
        const auto oldGeneration = s.Generation;
        retired = std::move(s); s = State::Slot{};
        s.Generation = oldGeneration; AdvanceIdentity(s.Generation); // zero burns the slot
        _state->Condition.notify_all();
    }
    // Empty storage and return charge before releasing the self/code pins.
    retired.QueueStorage.reset();
    static_cast<void>(retired.Budget.Release());
    retired.Self.reset(); retired.Code.reset();
    return Result<void>::Success();
}
} // namespace tye
