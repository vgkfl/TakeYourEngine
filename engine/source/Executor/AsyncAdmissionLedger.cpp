#include <Executor/include/coreOnly/tye/executor/AsyncAdmissionLedger.hpp>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <mutex>
#include <new>
#include <system_error>
#include <utility>

#include <Executor/include/coreOnly/tye/executor/AsyncAdmissionLedgerTestHooks.hpp>

namespace tye {
namespace {

std::atomic<bool> FailNextEntryAllocationFlag{false};
std::atomic<void (*)(const void*)> MutexAcquireHook{nullptr};
void RelockAdmissionMutex(std::unique_lock<std::mutex>& lock) {
    try {
        if (auto hook = MutexAcquireHook.load(std::memory_order_acquire)) hook(lock.mutex());
        lock.lock();
    } catch (const std::system_error&) {
        std::fputs("TYE fatal: Host async admission synchronization failed.\n", stderr);
        std::abort();
    }
}
std::unique_lock<std::mutex> LockAdmissionMutex(std::mutex& mutex) {
    std::unique_lock<std::mutex> lock(mutex, std::defer_lock);
    RelockAdmissionMutex(lock);
    return lock;
}

}  // namespace

namespace detail {

struct AsyncAdmissionLedgerState final {
    struct Entry final {
        struct Waiter final {
            std::weak_ptr<AsyncAdmissionLedger::ExecutionWake> Wake;
            const AsyncAdmissionLedger::ExecutionWake* Identity = nullptr;
            std::uint64_t Sequence = 0;
        };
        ModuleGenerationOwner Owner;
        AsyncRuntimeGrant Grant;
        std::uint64_t WorkBytes = 0;
        std::uint64_t ResultBytes = 0;
        std::uint32_t ConcurrentTasks = 0;
        std::uint32_t ReservedExecutionPermits = 0;
        std::size_t ActiveReservations = 0;
        std::vector<Waiter> Waiters;
    };

    explicit AsyncAdmissionLedgerState(std::size_t maximum)
        : MaximumGrants(std::max<std::size_t>(1, maximum)) {
        Entries.reserve(std::min<std::size_t>(MaximumGrants, 256));
    }

    [[nodiscard]] Entry* Find(
        ModuleGenerationOwner owner,
        AsyncScopeIdentity scope) noexcept {
        const auto found = std::find_if(
            Entries.begin(), Entries.end(), [&](const auto& entry) {
                return entry.Owner == owner && entry.Grant.Scope == scope;
            });
        return found == Entries.end() ? nullptr : &*found;
    }

    void Release(
        ModuleGenerationOwner owner,
        AsyncScopeIdentity scope,
        std::uint64_t planFingerprint,
        AsyncAdmissionResource resource,
        std::uint64_t amount) noexcept {
        auto lock = LockAdmissionMutex(Mutex);
        auto* entry = Find(owner, scope);
        if (entry == nullptr ||
            entry->Grant.PlanFingerprint != planFingerprint) {
            return;
        }
        switch (resource) {
            case AsyncAdmissionResource::WorkBytes:
                entry->WorkBytes -= std::min(entry->WorkBytes, amount);
                break;
            case AsyncAdmissionResource::ResultBytes:
                entry->ResultBytes -= std::min(entry->ResultBytes, amount);
                break;
            case AsyncAdmissionResource::Concurrency:
                entry->ConcurrentTasks -= std::min<std::uint32_t>(
                    entry->ConcurrentTasks,
                    static_cast<std::uint32_t>(amount));
                break;
            case AsyncAdmissionResource::Nesting:
                break;
            case AsyncAdmissionResource::Execution:
                entry->ReservedExecutionPermits -= std::min<std::uint32_t>(
                    entry->ReservedExecutionPermits, static_cast<std::uint32_t>(amount));
                break;
        }
        if (entry->ActiveReservations != 0) --entry->ActiveReservations;
        const auto cutoff = NextWaitSequence - 1;
        std::erase_if(entry->Waiters, [](const auto& item) { return item.Wake.expired(); });
        if (entry->ActiveReservations == 0 && entry->WorkBytes == 0 &&
            entry->ResultBytes == 0 && entry->ConcurrentTasks == 0 &&
            entry->ReservedExecutionPermits == 0 && entry->Waiters.empty()) {
            Entries.erase(Entries.begin() + (entry - Entries.data()));
        }
        if (resource != AsyncAdmissionResource::Execution) return;
        // Re-registration gets a later sequence. Notify only the finite set
        // present at this release, outside the ledger lock and without allocation.
        for (;;) {
            entry = Find(owner, scope);
            if (!entry || entry->Grant.PlanFingerprint != planFingerprint) return;
            const auto waiting = std::find_if(entry->Waiters.begin(), entry->Waiters.end(),
                [cutoff](const auto& item) { return item.Sequence <= cutoff; });
            if (waiting == entry->Waiters.end()) {
                if (entry->ActiveReservations == 0 && entry->Waiters.empty())
                    Entries.erase(Entries.begin() + (entry - Entries.data()));
                return;
            }
            auto wake = waiting->Wake.lock();
            entry->Waiters.erase(waiting);
            lock.unlock();
            if (wake) wake->Ready();
            // Ready may release its caller's final reference. Its destructor
            // has the same reentry rights as the notification itself.
            wake.reset();
            RelockAdmissionMutex(lock);
        }
    }

    mutable std::mutex Mutex;
    std::vector<Entry> Entries;
    std::size_t MaximumGrants = 0;
    std::uint64_t NextWaitSequence = 1;
};

}  // namespace detail

AsyncAdmissionReservation::~AsyncAdmissionReservation() {
    Reset();
}

AsyncAdmissionReservation::AsyncAdmissionReservation(
    AsyncAdmissionReservation&& other) noexcept
    : _state(std::move(other._state)),
      _owner(other._owner),
      _scope(other._scope),
      _planFingerprint(other._planFingerprint),
      _resource(other._resource),
      _amount(other._amount) {
    other._owner = {};
    other._scope = AsyncScopeIdentity{};
    other._planFingerprint = 0;
    other._amount = 0;
}

AsyncAdmissionReservation& AsyncAdmissionReservation::operator=(
    AsyncAdmissionReservation&& other) noexcept {
    if (this == &other) return *this;
    // Install the incoming token before releasing the old one: its wake may
    // refill this holder, destroy it, or destroy the now-empty source holder.
    AsyncAdmissionReservation retired(std::move(*this));
    _state = std::move(other._state);
    _owner = other._owner;
    _scope = other._scope;
    _planFingerprint = other._planFingerprint;
    _resource = other._resource;
    _amount = other._amount;
    other._owner = {};
    other._scope = AsyncScopeIdentity{};
    other._planFingerprint = 0;
    other._amount = 0;
    return *this;
}

void AsyncAdmissionReservation::Reset() noexcept {
    auto state = std::move(_state);
    const auto owner = std::exchange(_owner, ModuleGenerationOwner{});
    const auto scope = std::exchange(_scope, AsyncScopeIdentity{});
    const auto fingerprint = std::exchange(_planFingerprint, 0);
    const auto resource = std::exchange(_resource, AsyncAdmissionResource::WorkBytes);
    const auto amount = std::exchange(_amount, 0);
    // Release invokes Host wakes. No member access may follow that call.
    if (state != nullptr) {
        state->Release(owner, scope, fingerprint, resource, amount);
    }
}

AsyncAdmissionLedger::AsyncAdmissionLedger(std::size_t maximumGrants)
    : _state(std::make_shared<detail::AsyncAdmissionLedgerState>(
          maximumGrants)) {}

Result<AsyncAdmissionReservation> AsyncAdmissionLedger::Reserve(
    ModuleGenerationOwner owner,
    const AsyncRuntimeGrant& grant,
    AsyncAdmissionResource resource,
    std::uint64_t amount,
    AsyncAdmissionBackpressure* backpressure,
    const std::shared_ptr<ExecutionWake>& executionWake) noexcept {
    if (!owner.IsValid() || !grant.IsValid() ||
        grant.PlanFingerprint !=
            ComputeAsyncRuntimePlanFingerprint(owner, grant)) {
        return Result<AsyncAdmissionReservation>::Failure(
            "async.admission_grant_invalid",
            "Async admission requires an exact Host-owned immutable grant.");
    }
    std::uint64_t limit = 0;
    switch (resource) {
        case AsyncAdmissionResource::WorkBytes:
            limit = grant.WorkBudgetBytes;
            break;
        case AsyncAdmissionResource::ResultBytes:
            limit = grant.ResultBudgetBytes;
            break;
        case AsyncAdmissionResource::Concurrency:
            limit = grant.MaxAdmittedTasks;
            break;
        case AsyncAdmissionResource::Execution:
            limit = grant.MaxExecutingTasks;
            break;
        case AsyncAdmissionResource::Nesting:
            return Result<AsyncAdmissionReservation>::Failure(
                "async.admission_resource_invalid",
                "Nesting admission does not reserve shared capacity.");
    }
    if (amount == 0) {
        return Result<AsyncAdmissionReservation>::Failure(
            "async.admission_amount_invalid",
            "Async admission reservations require a non-zero charged amount.");
    }

    AsyncAdmissionReservation reservation;
    reservation._owner = owner;
    reservation._scope = grant.Scope;
    reservation._planFingerprint = grant.PlanFingerprint;
    reservation._resource = resource;
    reservation._amount = amount;
    try {
        auto lock = LockAdmissionMutex(_state->Mutex);
        auto* entry = _state->Find(owner, grant.Scope);
        if (entry != nullptr && entry->Grant != grant) {
            return Result<AsyncAdmissionReservation>::Failure(
                "async.admission_grant_conflict",
                "The owner and async scope are already pinned to a different Host grant.");
        }

        std::uint64_t observed = 0;
        if (entry != nullptr) {
            switch (resource) {
                case AsyncAdmissionResource::WorkBytes:
                    observed = entry->WorkBytes;
                    break;
                case AsyncAdmissionResource::ResultBytes:
                    observed = entry->ResultBytes;
                    break;
                case AsyncAdmissionResource::Concurrency:
                    observed = entry->ConcurrentTasks;
                    break;
                case AsyncAdmissionResource::Execution:
                    observed = entry->ReservedExecutionPermits;
                    break;
                case AsyncAdmissionResource::Nesting:
                    break;
            }
        }
        if (amount > limit || observed > limit - amount) {
            if (resource == AsyncAdmissionResource::Execution && executionWake && entry) {
                std::erase_if(entry->Waiters, [](const auto& item) { return item.Wake.expired(); });
                const bool registered = std::any_of(entry->Waiters.begin(), entry->Waiters.end(),
                    [&](const auto& item) { return item.Identity == executionWake.get(); });
                if (!registered) {
                    if (entry->Waiters.size() >= entry->Grant.MaxAdmittedTasks ||
                        _state->NextWaitSequence == std::numeric_limits<std::uint64_t>::max()) {
                        return Result<AsyncAdmissionReservation>::Failure(
                            "async.execution_wait_capacity_exhausted", "Execution wake capacity is exhausted.");
                    }
                    entry->Waiters.push_back({executionWake, executionWake.get(), _state->NextWaitSequence++});
                }
            }
            if (backpressure != nullptr) {
                *backpressure = AsyncAdmissionBackpressure{
                    owner,
                    grant.Scope,
                    resource,
                    limit,
                    observed,
                    amount,
                    grant.PlanFingerprint,
                };
            }
            const char* code =
                resource == AsyncAdmissionResource::WorkBytes
                    ? "async.admission_work_budget_exhausted"
                    : resource == AsyncAdmissionResource::ResultBytes
                          ? "async.admission_result_budget_exhausted"
                          : resource == AsyncAdmissionResource::Concurrency
                                ? "async.admission_concurrency_exhausted"
                                : resource == AsyncAdmissionResource::Execution
                                      ? "async.execution_permit_unavailable"
                                      : "async.admission_resource_invalid";
            return Result<AsyncAdmissionReservation>::Failure(
                code,
                "The owner-generation async grant has insufficient remaining capacity.");
        }
        if (entry != nullptr &&
            entry->ActiveReservations ==
                std::numeric_limits<std::size_t>::max()) {
            return Result<AsyncAdmissionReservation>::Failure(
                "async.admission_reservation_capacity_exhausted",
                "The Host async grant cannot retain another reservation.");
        }

        if (entry == nullptr) {
            if (_state->Entries.size() >= _state->MaximumGrants) {
                return Result<AsyncAdmissionReservation>::Failure(
                    "async.admission_grant_capacity_exhausted",
                    "The bounded Host async grant ledger is full.");
            }
            if (FailNextEntryAllocationFlag.exchange(
                    false, std::memory_order_acq_rel)) {
                throw std::bad_alloc{};
            }
            detail::AsyncAdmissionLedgerState::Entry inserted{owner, grant};
            inserted.Waiters.reserve(grant.MaxAdmittedTasks);
            switch (resource) {
                case AsyncAdmissionResource::WorkBytes:
                    inserted.WorkBytes = amount;
                    break;
                case AsyncAdmissionResource::ResultBytes:
                    inserted.ResultBytes = amount;
                    break;
                case AsyncAdmissionResource::Concurrency:
                    inserted.ConcurrentTasks =
                        static_cast<std::uint32_t>(amount);
                    break;
                case AsyncAdmissionResource::Nesting:
                    break;
                case AsyncAdmissionResource::Execution:
                    inserted.ReservedExecutionPermits = static_cast<std::uint32_t>(amount);
                    break;
            }
            inserted.ActiveReservations = 1;
            _state->Entries.push_back(std::move(inserted));
        } else {
            switch (resource) {
                case AsyncAdmissionResource::WorkBytes:
                    entry->WorkBytes += amount;
                    break;
                case AsyncAdmissionResource::ResultBytes:
                    entry->ResultBytes += amount;
                    break;
                case AsyncAdmissionResource::Concurrency:
                    entry->ConcurrentTasks +=
                        static_cast<std::uint32_t>(amount);
                    break;
                case AsyncAdmissionResource::Nesting:
                    break;
                case AsyncAdmissionResource::Execution:
                    entry->ReservedExecutionPermits += static_cast<std::uint32_t>(amount);
                    break;
            }
            ++entry->ActiveReservations;
        }
        reservation._state = _state;
        return Result<AsyncAdmissionReservation>::Success(
            std::move(reservation));
    } catch (...) {
        return Result<AsyncAdmissionReservation>::Failure(
            "async.admission_ledger_allocation_failed",
            "The Host could not retain bounded async admission state.");
    }
}

void AsyncAdmissionLedger::CancelExecutionWait(
    ModuleGenerationOwner owner, const AsyncRuntimeGrant& grant, const ExecutionWake* wake) noexcept {
    auto lock = LockAdmissionMutex(_state->Mutex);
    auto* entry = _state->Find(owner, grant.Scope);
    if (!entry || entry->Grant.PlanFingerprint != grant.PlanFingerprint) return;
    std::erase_if(entry->Waiters, [wake](const auto& item) {
        // Identity comparison does not promote unrelated weak subscribers: a
        // temporary last owner would otherwise run its destructor under Mutex.
        return item.Wake.expired() || item.Identity == wake;
    });
    if (entry->ActiveReservations == 0 && entry->Waiters.empty())
        _state->Entries.erase(_state->Entries.begin() + (entry - _state->Entries.data()));
}

Result<void> AsyncAdmissionLedger::ValidateNesting(
    ModuleGenerationOwner owner,
    const AsyncRuntimeGrant& grant,
    std::uint32_t parentDepth,
    AsyncAdmissionBackpressure* backpressure) const noexcept {
    if (!owner.IsValid() || !grant.IsValid() ||
        grant.PlanFingerprint !=
            ComputeAsyncRuntimePlanFingerprint(owner, grant)) {
        return Result<void>::Failure(
            "async.admission_grant_invalid",
            "Async nesting admission requires an exact Host-owned immutable grant.");
    }
    if (parentDepth >= grant.MaxNestedDepth) {
        if (backpressure != nullptr) {
            *backpressure = AsyncAdmissionBackpressure{
                owner,
                grant.Scope,
                AsyncAdmissionResource::Nesting,
                grant.MaxNestedDepth,
                parentDepth,
                1,
                grant.PlanFingerprint,
            };
        }
        return Result<void>::Failure(
            "async.admission_nesting_exhausted",
            "The owner-generation async grant has reached its maximum TaskGroup nesting depth.");
    }
    return Result<void>::Success();
}

std::vector<AsyncAdmissionUsageSnapshot> AsyncAdmissionLedger::Snapshot() const {
    auto lock = LockAdmissionMutex(_state->Mutex);
    std::vector<AsyncAdmissionUsageSnapshot> result;
    result.reserve(_state->Entries.size());
    for (const auto& entry : _state->Entries) {
        result.push_back(AsyncAdmissionUsageSnapshot{
            entry.Owner,
            entry.Grant.Scope,
            entry.Grant.PlanFingerprint,
            entry.Grant.WorkBudgetBytes,
            entry.WorkBytes,
            entry.Grant.ResultBudgetBytes,
            entry.ResultBytes,
            entry.Grant.MaxAdmittedTasks,
            entry.ConcurrentTasks,
            entry.ActiveReservations,
            entry.Grant.MaxExecutingTasks,
            entry.ReservedExecutionPermits,
            entry.Waiters.size(),
        });
    }
    return result;
}

namespace async_admission_ledger_test {

void FailNextEntryAllocation() noexcept {
    FailNextEntryAllocationFlag.store(true, std::memory_order_release);
}
void SetMutexAcquireHook(void (*hook)(const void*)) noexcept {
    MutexAcquireHook.store(hook, std::memory_order_release);
}

}  // namespace async_admission_ledger_test

}  // namespace tye
