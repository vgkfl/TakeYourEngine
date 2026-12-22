#include <common/include/coreOnly/tye/common/WorkLifecycle.hpp>
#include <common/include/coreOnly/tye/common/IdentityTestAccess.hpp>
#include <common/include/coreOnly/tye/common/CheckedIdentity.hpp>
#include <Executor/include/coreOnly/tye/executor/AsyncTaskGroupRuntime.hpp>
#include <Executor/include/coreOnly/tye/executor/AsyncCommandContext.hpp>
#include <Executor/include/coreOnly/tye/executor/AsyncAdmissionLedger.hpp>
#include <Executor/include/coreOnly/tye/executor/AsyncTaskGroupRuntimeTestHooks.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <mutex>
#include <new>
#include <optional>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <oneapi/tbb/global_control.h>
#include <oneapi/tbb/task_arena.h>
#include <oneapi/tbb/task_group.h>

namespace tye {
namespace {

thread_local AsyncTaskGroupHandle ActiveTaskGroup;
thread_local AsyncTaskHandle ActiveTask;
struct ExecutionPermitFrame {
    const AsyncAdmissionLedger* Ledger = nullptr;
    ModuleGenerationOwner Owner;
    std::uint64_t Plan = 0;
    AsyncScopeIdentity Scope;
};
thread_local const ExecutionPermitFrame* ActiveExecutionPermit = nullptr;
thread_local const AsyncTaskContext* ActiveTaskContext = nullptr;
thread_local const HostCallbackExecutionScope* ActiveTaskExecution = nullptr;
thread_local const void* ActiveInvokeLane = nullptr;
std::atomic<bool> RetainedCoordinatorAlive{true};
std::atomic<bool> FailNextTaskRecordPublishFlag{false};
std::atomic<bool> FailNextTaskDispatcherPublishFlag{false};
std::atomic<void (*)() noexcept> TaskDispatcherIdleHook{nullptr};
std::atomic<void (*)() noexcept> TaskDispatcherRefundHook{nullptr};
std::atomic<bool> FailNextQuiesceCommitFlag{false};
std::atomic<void (*)(const void*)> MutexAcquireHook{nullptr};
template<class Body>
decltype(auto) TaskGroupSynchronizationBoundary(Body&& body) {
    try {
        return std::forward<Body>(body)();
    } catch (const std::system_error&) {
        std::fputs("TYE fatal: Host TaskGroup synchronization failed.\n", stderr);
        std::abort();
    }
}
void RelockTaskGroupMutex(std::unique_lock<std::mutex>& lock) {
    TaskGroupSynchronizationBoundary([&] {
        if (auto hook = MutexAcquireHook.load(std::memory_order_acquire)) hook(lock.mutex());
        lock.lock();
    });
}
std::unique_lock<std::mutex> LockTaskGroupMutex(std::mutex& mutex) {
    std::unique_lock<std::mutex> lock(mutex, std::defer_lock);
    RelockTaskGroupMutex(lock);
    return lock;
}
template<class... Args>
decltype(auto) WaitTaskGroupCondition(std::condition_variable& condition,
    std::unique_lock<std::mutex>& lock, Args&&... args) {
    return TaskGroupSynchronizationBoundary([&]() -> decltype(auto) {
        return condition.wait(lock, std::forward<Args>(args)...);
    });
}
template<class Time, class Predicate>
bool WaitTaskGroupUntil(std::condition_variable& condition,
    std::unique_lock<std::mutex>& lock, Time deadline, Predicate&& predicate) {
    return TaskGroupSynchronizationBoundary([&] {
        return condition.wait_until(lock, deadline, std::forward<Predicate>(predicate));
    });
}
template<class Duration, class Predicate>
bool WaitTaskGroupFor(std::condition_variable& condition,
    std::unique_lock<std::mutex>& lock, Duration duration, Predicate&& predicate) {
    return TaskGroupSynchronizationBoundary([&] {
        return condition.wait_for(lock, duration, std::forward<Predicate>(predicate));
    });
}
using Cost = async_task_group_runtime_test::Cost;
using CostObservation = async_task_group_runtime_test::CostObservation;
thread_local std::shared_ptr<CostObservation> NewRuntimeObservation;
std::uint64_t CostNow() noexcept {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}
void CostAdd(CostObservation* observation, Cost cost, std::uint64_t value = 1) noexcept {
    if (observation) observation->Values[static_cast<unsigned>(cost)].fetch_add(value, std::memory_order_relaxed);
}
struct CostSpan {
    CostObservation* Observation; Cost Metric; std::uint64_t Start;
    CostSpan(CostObservation* observation, Cost metric) noexcept
        : Observation(observation), Metric(metric), Start(observation ? CostNow() : 0) {}
    ~CostSpan() { if (Observation) CostAdd(Observation, Metric, CostNow() - Start); }
};
struct CostVisits {
    CostObservation* Observation; Cost Metric; std::uint64_t Count = 0;
    void Visit() noexcept { if (Observation) ++Count; }
    ~CostVisits() { CostAdd(Observation, Metric, Count); }
};

std::chrono::steady_clock::time_point JoinDeadline(std::uint64_t nanoseconds) noexcept {
    using Clock = std::chrono::steady_clock;
    using Nanoseconds = std::chrono::nanoseconds;
    const auto now = Clock::now();
    // Check the unsigned input before narrowing, then the time-point addition.
    // Keep ordinary budgets exact; an unrepresentable deadline remains future.
    if (nanoseconds > static_cast<std::uint64_t>(Nanoseconds::max().count()))
        return Clock::time_point::max();
    const auto delay = std::chrono::duration_cast<Clock::duration>(
        Nanoseconds(static_cast<Nanoseconds::rep>(nanoseconds)));
    if (now > Clock::time_point::max() - delay) return Clock::time_point::max();
    return now + delay;
}

bool Overlaps(
    const AsyncAccessPartition& left,
    const AsyncAccessPartition& right) noexcept {
    return left.Key == right.Key && left.Begin < right.End &&
           right.Begin < left.End;
}

bool ModeWithin(
    CommandAccessMode child,
    CommandAccessMode parent) noexcept {
    return child == CommandAccessMode::Read ||
           parent == CommandAccessMode::Write;
}

bool CancellationRequested(const void* context) noexcept {
    return static_cast<const WorkLifecycle*>(context)->IsCancellationRequested();
}

class RetainedArenaRegistry final {
  public:
    using ReapFunction = bool (*)(const std::shared_ptr<void> &) noexcept;

    struct Entry final {
        std::shared_ptr<void> State;
        ReapFunction Reap = nullptr;
        std::uint64_t Provider = 0;
    };

    static constexpr std::size_t HardCapacity = 65'536;
    static constexpr std::uint64_t HardServicePollNanoseconds = 100'000'000;
    static constexpr std::uint32_t HardFinalizeAttempts = 64;

    struct Reservation final {
        std::uint32_t Index = Handle<void>::InvalidIndex;
        std::uint32_t Generation = 0;
        std::uint64_t Provider = 0;
        std::uint64_t PolicyRevision = 0;

        [[nodiscard]] bool IsValid() const noexcept {
            return Index != Handle<void>::InvalidIndex && Generation != 0;
        }
    };

    enum class ReserveResult : std::uint8_t {
        Success,
        CapacityExhausted,
        LogicalCapacityExhausted,
        ServiceUnavailable,
    };

    RetainedArenaRegistry() noexcept = default;

    ~RetainedArenaRegistry() {
        const auto shutdown = Shutdown(ShutdownMode::ProcessTeardown);
        RetainedCoordinatorAlive.store(false, std::memory_order_release);
        if (shutdown)
            return;

        // A permanently blocked callback must keep its arena and DSO lifetime
        // alive through process teardown. The service has already received stop
        // and its thread handle is no longer joinable; this emergency storage
        // was reserved during Host configuration.
        auto lock = LockTaskGroupMutex(_mutex);
        if (_shutdownQuarantine != nullptr) {
            for (auto &slot : _slots) {
                if (slot.Value.State != nullptr) {
                    _shutdownQuarantine->push_back(std::move(slot.Value.State));
                }
            }
            static_cast<void>(_shutdownQuarantine.release());
        }
    }

    Result<void> Configure(AsyncRetainedArenaHostPolicy policy) noexcept {
        if (policy.Capacity == 0 || policy.Capacity > HardCapacity ||
            policy.ServicePollNanoseconds == 0 ||
            policy.ServicePollNanoseconds > HardServicePollNanoseconds ||
            policy.MaxFinalizeAttempts == 0 ||
            policy.MaxFinalizeAttempts > HardFinalizeAttempts) {
            auto lock = LockTaskGroupMutex(_mutex);
            ++_policyFailures;
            return Result<void>::Failure(
                "async.retained_arena_policy_invalid",
                "The Host retained-arena policy has an invalid capacity or "
                "service interval.");
        }
        auto lock = LockTaskGroupMutex(_mutex);
        if (_hostThread == std::thread::id{}) {
            _hostThread = std::this_thread::get_id();
        } else if (_hostThread != std::this_thread::get_id()) {
            ++_policyFailures;
            return Result<void>::Failure(
                "async.retained_arena_host_thread_mismatch",
                "The Host retained-arena policy must be configured by its "
                "lifecycle thread.");
        }
        if (_hostStopping || _hostShutdown) {
            ++_policyFailures;
            return Result<void>::Failure(
                "async.retained_arena_host_stopping",
                "The Host retained-arena policy cannot change during or after "
                "shutdown.");
        }
        if (_configured && SamePolicy(_policy, policy)) {
            return Result<void>::Success();
        }
        if (_liveRuntimes != 0 || _reservations != 0 || _resident != 0 ||
            _joinInProgress || _finalizeInProgress) {
            ++_policyFailures;
            return Result<void>::Failure(
                "async.retained_arena_policy_busy",
                "The Host retained-arena policy can change only while every "
                "WorkerArena and service owner is idle.");
        }
        if (_policyRevision == std::numeric_limits<std::uint64_t>::max()) {
            return Result<void>::Failure("async.retained_policy_identity_exhausted",
                "Retained arena policy identities are exhausted.");
        }
        try {
            std::vector<Slot> slots(policy.Capacity);
            auto quarantine =
                std::make_unique<std::vector<std::shared_ptr<void>>>();
            quarantine->reserve(policy.Capacity);
            _slots.swap(slots);
            _shutdownQuarantine = std::move(quarantine);
        } catch (...) {
            ++_policyFailures;
            return Result<void>::Failure(
                "async.retained_arena_policy_allocation_failed",
                "The Host could not allocate the bounded retained-arena slot "
                "table.");
        }
        _policy = policy;
        _configured = true;
        AdvanceCounter(_policyRevision);
        WakeWorkerLocked();
        return Result<void>::Success();
    }

    bool NotifyRuntimeCreated(std::size_t logicalCapacity) noexcept {
        auto lock = LockTaskGroupMutex(_mutex);
        if (_hostThread == std::thread::id{}) {
            _hostThread = std::this_thread::get_id();
        }
        if (_hostStopping || _hostShutdown) {
            ++_serviceFailures;
            return false;
        }
        if (!EnsureConfiguredLocked() || logicalCapacity == 0 ||
            logicalCapacity > _slots.size()) {
            ++_policyFailures;
            return false;
        }
        if (_policy.ServiceEnabled && !StartWorkerLocked()) {
            return false;
        }
        ++_liveRuntimes;
        WakeWorkerLocked();
        return true;
    }

    void NotifyRuntimeDestroyed() noexcept {
        auto lock = LockTaskGroupMutex(_mutex);
        if (_liveRuntimes != 0)
            --_liveRuntimes;
        WakeWorkerLocked();
    }

    void NotifyRuntimeRetiring() noexcept {
        auto lock = LockTaskGroupMutex(_mutex);
        if (_retiringRuntimes < _liveRuntimes)
            ++_retiringRuntimes;
        WakeWorkerLocked();
    }

    void NotifyRetiringRuntimeDestroyed() noexcept {
        auto lock = LockTaskGroupMutex(_mutex);
        if (_retiringRuntimes != 0)
            --_retiringRuntimes;
        if (_liveRuntimes != 0)
            --_liveRuntimes;
        WakeWorkerLocked();
    }

    ReserveResult Reserve(std::uint64_t provider, std::size_t logicalCapacity,
                          Reservation &reservation) noexcept {
        auto lock = LockTaskGroupMutex(_mutex);
        if (_hostStopping || _hostShutdown || !_configured ||
            !_policy.ServiceEnabled) {
            ++_serviceFailures;
            return ReserveResult::ServiceUnavailable;
        }
        std::size_t providerEntries = 0;
        for (const auto &candidate : _slots) {
            if ((candidate.Reserved &&
                 candidate.ReservationProvider == provider) ||
                (!candidate.Reserved && candidate.Value.State != nullptr &&
                 candidate.Value.Provider == provider)) {
                ++providerEntries;
            }
        }
        if (logicalCapacity == 0 || logicalCapacity > _slots.size()) {
            ++_logicalCapacityFailures;
            return ReserveResult::LogicalCapacityExhausted;
        }
        if (providerEntries >= logicalCapacity) {
            ++_logicalCapacityFailures;
            return ReserveResult::LogicalCapacityExhausted;
        }

        auto slot =
            std::find_if(_slots.begin(), _slots.end(), [](const auto &value) {
                return value.Generation != 0 && !value.Reserved && value.Value.State == nullptr;
            });
        if (slot == _slots.end()) {
            ++_capacityFailures;
            return ReserveResult::CapacityExhausted;
        }

        reservation =
            Reservation{static_cast<std::uint32_t>(slot - _slots.begin()),
                        slot->Generation, provider, _policyRevision};
        if (slot->Generation != 1)
            ++_slotReuses;
        slot->Reserved = true;
        slot->ReservationProvider = provider;
        ++_reservations;
        if (!StartWorkerLocked()) {
            slot->Reserved = false;
            slot->ReservationProvider = 0;
            --_reservations;
            reservation = {};
            _condition.notify_all();
            return ReserveResult::ServiceUnavailable;
        }
        WakeWorkerLocked();
        return ReserveResult::Success;
    }

    void Retain(Reservation reservation, Entry entry) noexcept {
        auto lock = LockTaskGroupMutex(_mutex);
        if (!MatchesReservation(reservation)) {
            return;
        }
        auto &slot = _slots[reservation.Index];
        slot.Value = std::move(entry);
        slot.Reserved = false;
        slot.ReservationProvider = 0;
        --_reservations;
        ++_resident;
        ++_retained;
        WakeWorkerLocked();
    }

    void Release(Reservation reservation) noexcept {
        auto lock = LockTaskGroupMutex(_mutex);
        if (!MatchesReservation(reservation)) {
            return;
        }
        auto &slot = _slots[reservation.Index];
        slot.Reserved = false;
        slot.ReservationProvider = 0;
        --_reservations;
        AdvanceGeneration(slot.Generation);
        WakeWorkerLocked();
    }

    [[nodiscard]] AsyncRetainedArenaRegistrySnapshot Snapshot() const noexcept {
        auto lock = LockTaskGroupMutex(_mutex);
        AsyncRetainedArenaRegistrySnapshot result;
        result.Capacity = _slots.size();
        result.PolicyRevision = _policyRevision;
        result.ServicePollNanoseconds = _policy.ServicePollNanoseconds;
        result.MaxFinalizeAttempts = _policy.MaxFinalizeAttempts;
        result.ServiceEnabled = _configured && _policy.ServiceEnabled;
        result.Reserved = _reservations;
        result.Resident = _resident;
        result.Retained = _retained;
        result.Reaped = _reaped;
        result.CapacityFailures = _capacityFailures;
        result.LogicalCapacityFailures = _logicalCapacityFailures;
        result.PolicyFailures = _policyFailures;
        result.ServiceFailures = _serviceFailures;
        result.BackgroundWorkers = _workerRunning ? 1 : 0;
        result.ServiceJoinInProgress = _joinInProgress;
        result.FinalizeInProgress = _finalizeInProgress;
        result.HostStopping = _hostStopping;
        result.HostShutdown = _hostShutdown;
        result.RetirementBlockers = _liveRuntimes + _reservations + _resident;
        result.WorkerStarts = _workerStarts;
        result.WorkerStops = _workerStops;
        result.PumpPasses = _pumpPasses;
        result.SlotReuses = _slotReuses;
        result.LiveRuntimes = _liveRuntimes;
        result.RetiringRuntimes = _retiringRuntimes;
        result.FinalizeAttempts = _finalizeAttempts;
        result.FinalizeSuccesses = _finalizeSuccesses;
        result.FinalizeFailures = _finalizeFailures;
        result.FinalizeRetryExhaustions = _finalizeRetryExhaustions;
        result.OneTbbFinalized = _finalizedForRuntime;
        return result;
    }

    void Pump() noexcept {
        {
            auto lock = LockTaskGroupMutex(_mutex);
            ++_pumpPasses;
        }
        for (std::size_t index = 0;; ++index) {
            Entry candidate;
            std::uint32_t generation = 0;
            {
                auto lock = LockTaskGroupMutex(_mutex);
                if (index >= _slots.size())
                    break;
                const auto &slot = _slots[index];
                if (slot.Reserved || slot.Value.State == nullptr ||
                    slot.Value.Reap == nullptr) {
                    continue;
                }
                candidate.State = slot.Value.State;
                candidate.Reap = slot.Value.Reap;
                candidate.Provider = slot.Value.Provider;
                generation = slot.Generation;
            }

            if (!candidate.Reap(candidate.State))
                continue;
            {
                auto lock = LockTaskGroupMutex(_mutex);
                auto &slot = _slots[index];
                if (!slot.Reserved && slot.Generation == generation &&
                    slot.Value.State == candidate.State) {
                    slot.Value = {};
                    AdvanceGeneration(slot.Generation);
                    --_resident;
                    ++_reaped;
                    WakeWorkerLocked();
                }
            }
        }
    }

    void NotifyRetainedProgress() noexcept {
        auto lock = LockTaskGroupMutex(_mutex);
        WakeWorkerLocked();
    }

    Result<void> Shutdown() noexcept {
        return Shutdown(ShutdownMode::HostLifecycle);
    }

    Result<void> ShutdownFromRetainedHost() noexcept {
        return Shutdown(ShutdownMode::RetainedHostLifecycle);
    }

  private:
    enum class ShutdownMode : std::uint8_t {
        HostLifecycle,
        RetainedHostLifecycle,
        ProcessTeardown,
    };

    Result<void> Shutdown(ShutdownMode mode) noexcept {
        std::uint32_t maximumAttempts = 1;
        std::uint64_t waitNanoseconds = 1;
        std::thread worker;
        {
            auto lock = LockTaskGroupMutex(_mutex);
            WaitTaskGroupCondition(_condition, lock, [this] { return !_shutdownInProgress; });
            if (_hostShutdown)
                return Result<void>::Success();
            if (_hostThread != std::thread::id{} &&
                _hostThread != std::this_thread::get_id() &&
                mode == ShutdownMode::HostLifecycle) {
                return Result<void>::Failure(
                    "async.host_shutdown_wrong_thread",
                    "Host shutdown must run on the process lifecycle thread.");
            }
            _shutdownInProgress = true;
            _hostStopping = true;
            _stopRequested = true;
            maximumAttempts = _policy.MaxFinalizeAttempts;
            waitNanoseconds = _policy.ServicePollNanoseconds;
            WakeWorkerLocked();
        }

        for (std::uint32_t attempt = 0; attempt < maximumAttempts; ++attempt) {
            Pump();
            auto lock = LockTaskGroupMutex(_mutex);
            if (IsIdleLocked())
                break;
            if (attempt + 1 == maximumAttempts)
                break;
            const auto observed = _serviceRevision;
            WaitTaskGroupFor(_condition, lock, std::chrono::nanoseconds(waitNanoseconds),
                                [this, observed] {
                                    return _serviceRevision != observed ||
                                           IsIdleLocked();
                                });
        }

        {
            auto lock = LockTaskGroupMutex(_mutex);
            if (_worker.joinable()) {
                if (_worker.get_id() == std::this_thread::get_id()) {
                    ++_serviceFailures;
                    if (mode == ShutdownMode::ProcessTeardown) {
                        // Process exit may run static destruction on the service
                        // thread itself. Stop is already published; detaching here
                        // only prevents std::thread from terminating process exit.
                        _worker.detach();
                        _workerRunning = false;
                        _joinInProgress = false;
                        _shutdownInProgress = false;
                        _condition.notify_all();
                        return Result<void>::Failure(
                            "async.retained_service_process_teardown_self_join",
                            "Process teardown detached its own retained service "
                            "after requesting stop.");
                    }
                    _shutdownInProgress = false;
                    _condition.notify_all();
                    return Result<void>::Failure(
                        "async.retained_service_self_join",
                        "Host shutdown cannot join the retained service from "
                        "its own thread.");
                }
                _joinInProgress = true;
                worker = std::move(_worker);
            }
        }
        if (worker.joinable()) {
            try {
                worker.join();
            } catch (...) {
                auto lock = LockTaskGroupMutex(_mutex);
                ++_serviceFailures;
                if (worker.joinable()) {
                    if (mode == ShutdownMode::ProcessTeardown) {
                        // A native join failure cannot be reported from static
                        // destruction while retaining a joinable thread object.
                        worker.detach();
                    } else {
                        _worker = std::move(worker);
                    }
                }
                _joinInProgress = false;
                _shutdownInProgress = false;
                _condition.notify_all();
                return Result<void>::Failure(
                    "async.retained_service_join_failed",
                    "Host shutdown could not join the retained service.");
            }
        }
        {
            auto lock = LockTaskGroupMutex(_mutex);
            _joinInProgress = false;
            _condition.notify_all();
            if (!IsIdleLocked()) {
                _shutdownInProgress = false;
                _condition.notify_all();
                return Result<void>::Failure("async.retirement_blocked",
                                             "Host shutdown retained a live "
                                             "WorkerArena or runtime owner.");
            }
        }

        for (std::uint32_t attempt = 0; attempt < maximumAttempts; ++attempt) {
            bool succeeded = false;
            {
                auto lock = LockTaskGroupMutex(_mutex);
                _finalizeInProgress = true;
            }
            try {
                oneapi::tbb::task_scheduler_handle scheduler{
                    oneapi::tbb::attach{}};
                succeeded = oneapi::tbb::finalize(scheduler, std::nothrow);
            } catch (...) {
                succeeded = false;
            }
            {
                auto lock = LockTaskGroupMutex(_mutex);
                ++_finalizeAttempts;
                if (succeeded) {
                    ++_finalizeSuccesses;
                } else {
                    ++_finalizeFailures;
                }
                _finalizedForRuntime = succeeded;
                _finalizeInProgress = false;
                if (succeeded) {
                    _hostShutdown = true;
                    _shutdownInProgress = false;
                    _condition.notify_all();
                    return Result<void>::Success();
                }
            }
            if (attempt + 1 < maximumAttempts) {
                std::this_thread::sleep_for(
                    std::chrono::nanoseconds(waitNanoseconds));
            }
        }
        {
            auto lock = LockTaskGroupMutex(_mutex);
            ++_finalizeRetryExhaustions;
            _shutdownInProgress = false;
            _condition.notify_all();
        }
        return Result<void>::Failure(
            "async.one_tbb_finalize_failed",
            "Host shutdown exhausted its bounded oneTBB finalize attempts.");
    }

    struct Slot final {
        std::uint32_t Generation = 1;
        bool Reserved = false;
        std::uint64_t ReservationProvider = 0;
        Entry Value;
    };

    static void AdvanceGeneration(std::uint32_t &generation) noexcept {
        AdvanceIdentity(generation);
    }

    static void AdvanceCounter(std::uint64_t &value) noexcept {
        TryAdvanceIdentity(value);
    }

    [[nodiscard]] static bool
    SamePolicy(const AsyncRetainedArenaHostPolicy &left,
               const AsyncRetainedArenaHostPolicy &right) noexcept {
        return left.Capacity == right.Capacity &&
               left.ServicePollNanoseconds == right.ServicePollNanoseconds &&
               left.MaxFinalizeAttempts == right.MaxFinalizeAttempts &&
               left.ServiceEnabled == right.ServiceEnabled;
    }

    [[nodiscard]] bool IsIdleLocked() const noexcept {
        return _liveRuntimes == 0 && _reservations == 0 && _resident == 0;
    }

    void WakeWorkerLocked() noexcept {
        AdvanceCounter(_serviceRevision);
        _condition.notify_all();
    }

    bool StartWorkerLocked() noexcept {
        if (_workerRunning)
            return true;
        if (_worker.joinable() || _hostStopping || _hostShutdown)
            return false;
        _stopRequested = false;
        try {
            _workerRunning = true;
            _worker = std::thread([this] { WorkerLoop(); });
            ++_workerStarts;
            return true;
        } catch (...) {
            _workerRunning = false;
            ++_serviceFailures;
            _condition.notify_all();
            return false;
        }
    }

    bool EnsureConfiguredLocked() noexcept {
        if (_configured)
            return true;
        try {
            std::vector<Slot> slots(_policy.Capacity);
            auto quarantine =
                std::make_unique<std::vector<std::shared_ptr<void>>>();
            quarantine->reserve(_policy.Capacity);
            _slots.swap(slots);
            _shutdownQuarantine = std::move(quarantine);
            _configured = true;
            AdvanceCounter(_policyRevision);
            return true;
        } catch (...) {
            ++_policyFailures;
            return false;
        }
    }

    [[nodiscard]] bool
    MatchesReservation(Reservation reservation) const noexcept {
        return reservation.IsValid() && reservation.Index < _slots.size() &&
               _slots[reservation.Index].Reserved &&
               _slots[reservation.Index].ReservationProvider ==
                   reservation.Provider &&
               _slots[reservation.Index].Generation == reservation.Generation &&
               reservation.PolicyRevision == _policyRevision;
    }

    void WorkerLoop() noexcept {
        auto lock = LockTaskGroupMutex(_mutex);
        std::uint64_t observedRevision = 0;
        for (;;) {
            WaitTaskGroupCondition(_condition, lock, [this, &observedRevision] {
                return _stopRequested || _serviceRevision != observedRevision;
            });
            if (_stopRequested)
                break;
            observedRevision = _serviceRevision;
            const bool shouldPump = _policy.ServiceEnabled && _resident != 0;
            lock.unlock();
            if (shouldPump)
                Pump();
            RelockTaskGroupMutex(lock);
        }
        _workerRunning = false;
        ++_workerStops;
        _condition.notify_all();
    }

    mutable std::mutex _mutex;
    std::vector<Slot> _slots;
    std::condition_variable _condition;
    std::thread _worker;
    std::thread::id _hostThread;
    std::unique_ptr<std::vector<std::shared_ptr<void>>> _shutdownQuarantine;
    AsyncRetainedArenaHostPolicy _policy;
    bool _configured = false;
    bool _workerRunning = false;
    bool _stopRequested = false;
    bool _joinInProgress = false;
    std::size_t _reservations = 0;
    std::size_t _resident = 0;
    std::size_t _retained = 0;
    std::size_t _reaped = 0;
    std::size_t _capacityFailures = 0;
    std::size_t _logicalCapacityFailures = 0;
    std::size_t _policyFailures = 0;
    std::size_t _serviceFailures = 0;
    std::size_t _workerStarts = 0;
    std::size_t _workerStops = 0;
    std::size_t _pumpPasses = 0;
    std::size_t _slotReuses = 0;
    std::size_t _finalizeAttempts = 0;
    std::size_t _finalizeSuccesses = 0;
    std::size_t _finalizeFailures = 0;
    std::size_t _finalizeRetryExhaustions = 0;
    std::size_t _liveRuntimes = 0;
    std::size_t _retiringRuntimes = 0;
    std::uint64_t _policyRevision = 0;
    std::uint64_t _serviceRevision = 1;
    bool _finalizeInProgress = false;
    bool _finalizedForRuntime = false;
    bool _hostStopping = false;
    bool _hostShutdown = false;
    bool _shutdownInProgress = false;
};

RetainedArenaRegistry &BlockedArenas() noexcept {
    static RetainedArenaRegistry registry;
    return registry;
}

class RetainedArenaRuntimeOwner final {
  public:
    explicit RetainedArenaRuntimeOwner(std::size_t logicalCapacity) noexcept
        : _configurationValid(
              BlockedArenas().NotifyRuntimeCreated(logicalCapacity)) {}

    ~RetainedArenaRuntimeOwner() {
        if (!_configurationValid)
            return;
        if (_retiring) {
            BlockedArenas().NotifyRetiringRuntimeDestroyed();
        } else {
            BlockedArenas().NotifyRuntimeDestroyed();
        }
    }

    RetainedArenaRuntimeOwner(const RetainedArenaRuntimeOwner &) = delete;
    RetainedArenaRuntimeOwner &
    operator=(const RetainedArenaRuntimeOwner &) = delete;

    [[nodiscard]] bool ConfigurationValid() const noexcept {
        return _configurationValid;
    }

    void BeginRetirement() noexcept {
        if (!_configurationValid || _retiring) return;
        _retiring = true;
        BlockedArenas().NotifyRuntimeRetiring();
    }

private:
    bool _configurationValid = false;
    bool _retiring = false;
};

}  // namespace

void async_task_group_runtime_test::ObserveNewRuntimes(std::shared_ptr<CostObservation> observation) noexcept {
    NewRuntimeObservation = std::move(observation);
}

struct AsyncTaskGroupRuntime::SharedState final
    : std::enable_shared_from_this<SharedState> {
    // One bounded Host allocation per runtime, never one control block per enqueue.
    // This mutex never acquires SharedState::Mutex; refunds also run on failure
    // paths which already hold that mutex.
    struct PhysicalCapacity final {
        static constexpr std::size_t None = std::numeric_limits<std::size_t>::max();
        struct Slot {
            bool Busy = false;
            bool CleanupOwner = false;
            ModuleGenerationOwner Owner;
            AsyncWorldIdentity World;
            std::uint64_t ExecutionSet = 0, PlanGeneration = 0, Partition = 0;
            std::uint64_t CostEnqueueReturned = 0;
        };
        const std::size_t OrdinaryCapacity;
        std::mutex Mutex;
        std::vector<Slot> Slots;
        std::vector<std::size_t> FreeOrdinary, FreeCleanup;
        std::size_t OrdinaryUsed = 0, CleanupReserved = 0, CleanupUsed = 0;
        std::size_t Rejections = 0;
        std::atomic<std::size_t> OutstandingOwners{0};
        PhysicalCapacity(std::size_t ordinary, std::size_t cleanup)
            : OrdinaryCapacity(ordinary), Slots(ordinary + cleanup) {
            FreeOrdinary.reserve(ordinary); FreeCleanup.reserve(cleanup);
            for (std::size_t i = ordinary; i != 0; --i) FreeOrdinary.push_back(i - 1);
            for (std::size_t i = ordinary + cleanup; i != ordinary; --i) FreeCleanup.push_back(i - 1);
        }
        std::size_t ReserveCleanup() noexcept {
            auto lock = LockTaskGroupMutex(Mutex);
            if (!FreeCleanup.empty()) {
                const auto index = FreeCleanup.back(); FreeCleanup.pop_back();
                Slots[index].CleanupOwner = true;
                ++CleanupReserved;
                return index;
            }
            ++Rejections;
            return None;
        }
        void ReleaseCleanup(std::size_t index) noexcept {
            auto lock = LockTaskGroupMutex(Mutex);
            Slots[index].CleanupOwner = false;
            if (!Slots[index].Busy) { --CleanupReserved; FreeCleanup.push_back(index); }
        }
        std::size_t ReserveShell(std::size_t cleanup, Slot identity) noexcept {
            auto lock = LockTaskGroupMutex(Mutex);
            auto index = cleanup;
            if (cleanup == None) {
                if (!FreeOrdinary.empty()) { index = FreeOrdinary.back(); FreeOrdinary.pop_back(); }
            }
            if (index == None || Slots[index].Busy) { ++Rejections; return None; }
            identity.Busy = true;
            identity.CleanupOwner = cleanup != None;
            Slots[index] = identity;
            if (cleanup == None) ++OrdinaryUsed; else ++CleanupUsed;
            OutstandingOwners.fetch_add(1, std::memory_order_release);
            return index;
        }
        void ReleaseShell(std::size_t index) noexcept {
            auto lock = LockTaskGroupMutex(Mutex);
            auto& slot = Slots[index];
            slot.Busy = false;
            if (index < OrdinaryCapacity) { --OrdinaryUsed; FreeOrdinary.push_back(index); }
            else {
                --CleanupUsed;
                if (!slot.CleanupOwner) { --CleanupReserved; FreeCleanup.push_back(index); }
            }
        }
        void ObserveEnqueueReturn(std::size_t index, std::uint64_t at) noexcept {
            auto lock = LockTaskGroupMutex(Mutex);
            Slots[index].CostEnqueueReturned = at;
        }
        std::uint64_t ObservedEnqueueReturn(std::size_t index) noexcept {
            auto lock = LockTaskGroupMutex(Mutex);
            return Slots[index].CostEnqueueReturned;
        }
        template<class Predicate> std::size_t Count(Predicate matches) noexcept {
            auto lock = LockTaskGroupMutex(Mutex);
            return static_cast<std::size_t>(std::count_if(Slots.begin(), Slots.end(),
                [&](const auto& slot) { return slot.Busy && matches(slot); }));
        }
    };
    struct CleanupLease final {
        std::shared_ptr<PhysicalCapacity> Capacity;
        std::size_t Index = PhysicalCapacity::None;
        ~CleanupLease() { if (Index != PhysicalCapacity::None) Capacity->ReleaseCleanup(Index); }
    };
    struct OwnedPayloadState final {
        std::weak_ptr<SharedState> State;
        AsyncTaskPayload Payload;
        AsyncOwnedTaskInvoke Invoke = nullptr;
        std::uint32_t (TYE_ABI_CALL *CInvoke)(const TyeTaskInvocationV2*) = nullptr;
        AsyncAdmissionReservation PayloadReservation;
        bool Armed = false;
        // Destruction never calls a module on a Host pump. A pre-admitted
        // cleanup lane must Drop (or Reclaim must disarm) before record removal.
        void DropNow() noexcept {
            if (!Armed) return;
            auto state = State.lock();
            bool failed = false;
            if (Payload.Drop) {
                try { Payload.Drop(Payload.Object); } catch (...) { failed = true; }
            }
            // Neither logical completion nor group removal refunds live payload.
            PayloadReservation.Reset();
            if (state) {
                auto lock = LockTaskGroupMutex(state->Mutex);
                state->BudgetBytes -= std::min(state->BudgetBytes, Payload.BudgetBytes);
                Armed = false;
                Payload = {};
                if (failed) state->AddDiagnostic(AsyncTaskDiagnosticKind::TaskFailed);
                state->Condition.notify_all();
            } else {
                Armed = false;
                Payload = {};
            }
        }
    };
    struct NativeTaskAccess final {
        struct Borrow { std::size_t Grant = 0; std::uint64_t Sequence = 0; CommandAccessMode Mode{};
            HostAccessGuardToken Guard; bool View = false, Releasing = false; std::uint64_t Offset = 0, Bytes = 0; };
        BudgetReservation Budget;
        std::vector<HostNativeGrantUse> Grants;
        std::array<Borrow, 256> Borrows{};
        std::uint64_t Identity = 0, NextBorrow = 1;
    };
    struct TaskRecord final {
        AsyncTaskSnapshot View;
        std::shared_ptr<void> Instance;
        AsyncTaskInvoke Invoke = nullptr;
        std::size_t ChargedBudgetBytes = 0;
        AsyncAdmissionReservation WorkBudgetReservation;
        AsyncAdmissionReservation ConcurrencyReservation;
        std::unique_ptr<OwnedPayloadState> Payload;
        AsyncTaskOutcome Outcome = AsyncTaskOutcome::Succeeded;
        std::unique_ptr<NativeTaskAccess> Native;
        std::uint64_t CostPublished = 0;
    };

    struct PayloadDropTicket;
    struct GroupRecord final {
        // Declared first so plugin instances/code are destroyed before this refund.
        CleanupLease Cleanup;
        CleanupLease PayloadCleanup;
        AsyncTaskGroupHandle Handle;
        AsyncTaskGroupState State = AsyncTaskGroupState::Open;
        ModuleGenerationOwner Owner;
        AsyncWorldIdentity World;
        LogicalCommandId ParentCommand;
        AsyncWorkToken ParentWork;
        AsyncTaskGroupHandle ParentGroup;
        AsyncTaskHandle ParentTask;
        AsyncTaskSubmitter Submitter;
        bool StructuredPayloads = false;
        // Completion of the creator's explicit wait, independent of task outcome.
        // Host retirement may wait again without consuming this public operation.
        bool ExplicitlyJoined = false;
        bool JoinInProgress = false;
        bool ReleasingPayloads = false;
        bool PayloadsDropped = false;
        bool PayloadDropWaiting = false;
        bool PayloadDropRunning = false;
        bool FinishOwnsCleanup = false;
        ExecutionAffinity ParentAffinity = ExecutionAffinity::AnyWorker;
        EffectiveInvocationPlacement ParentPlacement = EffectiveInvocationPlacement::LegacyAffinity;
        std::vector<AsyncAccessPartition> ParentAccess;
        std::uint32_t NestingDepth = 1;
        std::uint64_t StateRevision = 0;
        std::uint64_t LastStateChange = 0;
        std::size_t BudgetBytes = 0;
        std::size_t ChargedBudgetBytes = 0;
        std::uint64_t ExecutionSet = 0;
        std::uint64_t PlanGeneration = 0;
        std::uint64_t Partition = 0;
        std::uint64_t OriginEpoch = 0;
        std::size_t PendingTasks = 0;
        std::uint32_t ExecutingInvocations = 0;
        AsyncCancelReason CancelReason = AsyncCancelReason::Explicit;
        bool Failed = false;
        bool HasCancelledTask = false;
        WorkLifecycle Lifecycle;
        bool HostRetirementCallback = false;
        std::uint32_t CallbackGeneration = 1;
        std::shared_ptr<const void> CodeLifetime;
        AsyncRuntimeGrant Grant;
        // Before TaskRecords: original admission/code/storage outlives all
        // payloads and per-task grant references. Never reset under Mutex.
        std::shared_ptr<HostNativeClaimOwner> NativeClaim;
        std::shared_ptr<HostGuardUseSet> GuardUses;
        BudgetReservation NativeBudget;
        std::vector<HostNativeGrantUse> NativeAccess;
        HostNativeUseToken NativeUse;
        bool NativeSettled = false, NativeSettling = false;
        std::uint64_t CostReady = 0;
        AsyncAdmissionReservation WorkBudgetReservation;
        AsyncAdmissionReservation CleanupConcurrencyReservation;
        oneapi::tbb::task_group Tasks;
        std::vector<TaskRecord> TaskRecords;
        std::uint32_t Dispatchers = 0;
        std::shared_ptr<AsyncAdmissionLedger::ExecutionWake> ExecutionWake;
        bool WakeNeeded = false;
        oneapi::tbb::task_handle PayloadDropNode;
        std::shared_ptr<PayloadDropTicket> PayloadDrop;
    };

    struct PayloadDropTicket final {
        std::size_t Slot = PhysicalCapacity::None;
        std::atomic<bool> Published{false};
        std::atomic<bool> Retired{true};
    };
    struct PayloadDropDispatcher final {
        std::weak_ptr<SharedState> State;
        std::weak_ptr<GroupRecord> Group;
        std::shared_ptr<PhysicalCapacity> Physical;
        std::shared_ptr<PayloadDropTicket> Ticket;
        mutable bool Ran = false;
        void operator()() const noexcept {
            Ran = true;
            auto state = State.lock();
            auto group = Group.lock();
            if (!state || !group) return;
            {
                auto lock = LockTaskGroupMutex(state->Mutex);
                if (group->PayloadDrop != Ticket || group->PayloadDropRunning || group->PayloadsDropped ||
                    !group->ReleasingPayloads || !Ticket->Published.load(std::memory_order_acquire)) return;
                if (state->ActiveInvokeLanes >= state->Config.WorkerConcurrency) {
                    group->PayloadDropWaiting = true;
                    return;
                }
                ++state->ActiveInvokeLanes;
                group->PayloadDropRunning = true;
                state->Physical->OutstandingOwners.fetch_add(1, std::memory_order_relaxed);
            }
            for (auto& task : group->TaskRecords) if (task.Payload) task.Payload->DropNow();
            {
                auto lock = LockTaskGroupMutex(state->Mutex);
                group->PayloadsDropped = true;
                group->PayloadDropRunning = false;
                group->StateRevision = state->Touch();
                group->LastStateChange = state->Clock;
                state->Condition.notify_all();
            }
            state->RefundInvokeLane(group, false, false);
        }
        ~PayloadDropDispatcher() {
            if (!Ticket) return;
            if (!Ticket->Published.exchange(false, std::memory_order_acq_rel)) return;
            const auto slot = Ticket->Slot;
            Physical->ReleaseShell(slot);
            Ticket->Retired.store(true, std::memory_order_release);
            // An unpublished enqueue temporary may destruct under Mutex. Only
            // an actually entered dispatcher can run the locking wake path.
            if (Ran) {
                if (auto state = State.lock()) {
                    state->NeedsExecutionWake.store(true, std::memory_order_release);
                    state->WakeExecutionGroups();
                    auto group = Group.lock();
                    bool retire = false;
                    {
                        auto lock = LockTaskGroupMutex(state->Mutex);
                        retire = group && group->FinishOwnsCleanup && group->PayloadsDropped;
                    }
                    if (retire) {
                        AsyncTaskGroupRuntime view(state, InvocationViewTag{});
                        static_cast<void>(view.ReleaseTaskGroup(group->Handle));
                    }
                }
            }
            // The retained owner must survive the final strong state/group
            // references above. Shell capacity and physical lifetime differ.
            Physical->OutstandingOwners.fetch_sub(1, std::memory_order_release);
            if (RetainedCoordinatorAlive.load(std::memory_order_acquire)) BlockedArenas().NotifyRetainedProgress();
        }
    };

    struct ExecutionWakeGate final {
        std::mutex Mutex;
        bool Enabled = true;
    };
    struct GroupExecutionWake final : AsyncAdmissionLedger::ExecutionWake {
        std::weak_ptr<SharedState> State;
        std::shared_ptr<ExecutionWakeGate> Gate;
        AsyncTaskGroupHandle Group;
        void Ready() noexcept override {
            auto lock = LockTaskGroupMutex(Gate->Mutex);
            if (!Gate->Enabled) return;
            if (auto state = State.lock()) state->WakeExecutionGroup(Group);
        }
    };

    struct GroupSlot final {
        std::uint32_t Generation = 1;
        std::shared_ptr<GroupRecord> Record;
    };

    struct QuiescedOwner final {
        AsyncQuiesceToken Token;
        ModuleGenerationOwner Owner;
        AsyncWorldIdentity World;
        AsyncCancelReason Reason = AsyncCancelReason::Quiesce;
        AsyncQuiescePhase Phase = AsyncQuiescePhase::Prepared;
    };

    struct Dispatcher final {
        std::shared_ptr<SharedState> State;
        std::shared_ptr<GroupRecord> Group;
        std::size_t Slot = PhysicalCapacity::None;
        mutable bool Ran = false;
        std::uint64_t EnqueuedAt = 0;
        Dispatcher(std::shared_ptr<SharedState> state, std::shared_ptr<GroupRecord> group, std::size_t slot) noexcept
            : State(std::move(state)), Group(std::move(group)), Slot(slot),
              EnqueuedAt(State->Observation ? CostNow() : 0) {}
        Dispatcher(const Dispatcher&) = delete;
        Dispatcher& operator=(const Dispatcher&) = delete;
        Dispatcher(Dispatcher&& other) noexcept
            : State(std::move(other.State)), Group(std::move(other.Group)),
              Slot(std::exchange(other.Slot, PhysicalCapacity::None)), Ran(other.Ran), EnqueuedAt(other.EnqueuedAt) {}
        void operator()() const noexcept {
            Ran = true;
            const auto entered = State->Observation ? CostNow() : 0;
            if (State->Observation) {
                CostAdd(State->Observation.get(), Cost::DispatchCalls);
                CostAdd(State->Observation.get(), Cost::DispatchQueueNs, entered - EnqueuedAt);
            }
            State->RunDispatcher(Group, Slot, EnqueuedAt, entered);
        }
        ~Dispatcher() {
            if (Slot == PhysicalCapacity::None) return;
            auto capacity = State->Physical;
            Group.reset();
            capacity->ReleaseShell(Slot);
            if (Ran) {
                if (const auto hook = TaskDispatcherRefundHook.load(std::memory_order_acquire)) hook();
            }
            // Do not acquire State::Mutex here: unpublished enqueue temporaries
            // are destroyed while Submit holds it. Physical ownership survives
            // the quota refund until the captured state has also been released.
            State->Condition.notify_all();
            if (Ran) State->WakeExecutionGroups();
            State.reset();
            capacity->OutstandingOwners.fetch_sub(1, std::memory_order_release);
            if (Ran && RetainedCoordinatorAlive.load(std::memory_order_acquire))
                BlockedArenas().NotifyRetainedProgress();
        }
    };

    SharedState(
        std::uint64_t provider,
        AsyncTaskGroupRuntimeConfig requested,
        std::shared_ptr<AsyncAdmissionLedger> admission)
        : Provider(provider == 0 ? 1 : provider),
          Config(requested),
          RuntimeOwner(requested.MaxRetainedArenas),
          Arena(static_cast<int>(std::max<std::uint32_t>(
              1, requested.WorkerConcurrency)), 0),
          Admission(admission != nullptr
                        ? std::move(admission)
                        : std::make_shared<AsyncAdmissionLedger>()) {
        ConfigurationValid = RuntimeOwner.ConfigurationValid();
        Config.MaxGroups = std::max<std::size_t>(1, Config.MaxGroups);
        Config.MaxTasksPerGroup =
            std::max<std::size_t>(1, Config.MaxTasksPerGroup);
        Config.MaxQueuedTasks =
            std::max<std::size_t>(1, Config.MaxQueuedTasks);
        Config.MaxDiagnostics =
            std::max<std::size_t>(1, Config.MaxDiagnostics);
        Config.MaxBudgetBytes =
            std::max<std::size_t>(1, Config.MaxBudgetBytes);
        Config.MaxNestingDepth =
            std::max<std::uint32_t>(1, Config.MaxNestingDepth);
        Config.WorkerConcurrency =
            std::max<std::uint32_t>(1, Config.WorkerConcurrency);
        Config.MaxJoinNanoseconds =
            std::max<std::uint64_t>(1, Config.MaxJoinNanoseconds);
        if (Config.MaxQueuedTasks > std::numeric_limits<std::size_t>::max() - Config.WorkerConcurrency ||
            Config.MaxQueuedTasks + Config.WorkerConcurrency > std::numeric_limits<std::size_t>::max() - Config.MaxGroups) {
            ConfigurationValid = false;
            Physical = std::make_shared<PhysicalCapacity>(0, 0);
        } else {
            Physical = std::make_shared<PhysicalCapacity>(Config.MaxQueuedTasks + Config.WorkerConcurrency, Config.MaxGroups);
        }
        Groups.resize(Config.MaxGroups);
        Quiesced.reserve(Config.MaxGroups);
        Diagnostics.reserve(Config.MaxDiagnostics);
    }

    ~SharedState() {
        static_cast<void>(Shutdown());
    }

    std::size_t PhysicalBlockers(ModuleGenerationOwner owner = {}, AsyncWorldIdentity world = {},
        std::uint64_t execution = 0, std::uint64_t plan = 0, std::uint64_t partition = 0) const noexcept {
        return Physical->Count([&](const auto& slot) {
            return (!owner.IsValid() || slot.Owner == owner) && (!world.IsValid() || slot.World == world) &&
                (execution == 0 || slot.ExecutionSet == execution) && (plan == 0 || slot.PlanGeneration == plan) &&
                (partition == 0 || slot.Partition == partition);
        });
    }

    bool CanReleaseRetention() const noexcept {
        return ActiveInvokeLanes == 0 && Physical->OutstandingOwners.load(std::memory_order_acquire) == 0 &&
            std::none_of(Groups.begin(), Groups.end(), [](const auto& slot) { return slot.Record != nullptr; });
    }

    [[nodiscard]] RetainedArenaRegistry::ReserveResult
    EnsureRetentionReservation() noexcept {
        if (Retention.IsValid()) {
            return RetainedArenaRegistry::ReserveResult::Success;
        }
        RetainedArenaRegistry::Reservation reservation;
        const auto result = BlockedArenas().Reserve(
            Provider, Config.MaxRetainedArenas, reservation);
        if (result == RetainedArenaRegistry::ReserveResult::Success) {
            Retention = reservation;
        }
        return result;
    }

    [[nodiscard]] RetainedArenaRegistry::Reservation
    TakeRetentionReservation() noexcept {
        auto reservation = Retention;
        Retention = {};
        return reservation;
    }

    [[nodiscard]] std::uint64_t Touch() noexcept {
        TryAdvanceIdentity(Clock);
        TryAdvanceIdentity(Revision);
        LastProgress = Clock;
        return Revision;
    }

    static void AdvanceGeneration(std::uint32_t& generation) noexcept {
        AdvanceIdentity(generation);
    }

    [[nodiscard]] AsyncQuiesceToken AllocateQuiesceToken() noexcept {
        if (NextQuiesceGeneration == 0) return {};
        const AsyncQuiesceToken token{
            NextQuiesceIndex, NextQuiesceGeneration, Provider};
        AdvanceIdentityIndex(NextQuiesceIndex, NextQuiesceGeneration);
        return token;
    }

    [[nodiscard]] GroupRecord* Find(
        AsyncTaskGroupHandle handle) noexcept {
        if (!handle.IsValid() || handle.Provider != Provider ||
            handle.Index >= Groups.size()) {
            return nullptr;
        }
        auto& slot = Groups[handle.Index];
        return slot.Generation == handle.Generation && slot.Record != nullptr
                   ? slot.Record.get()
                   : nullptr;
    }

    [[nodiscard]] const GroupRecord* Find(
        AsyncTaskGroupHandle handle) const noexcept {
        return const_cast<SharedState*>(this)->Find(handle);
    }

    TaskRecord* FindTask(AsyncTaskHandle handle) noexcept {
        auto* group = Find(handle.Group);
        if (!group || handle.Index >= group->TaskRecords.size()) return nullptr;
        auto& task = group->TaskRecords[handle.Index];
        return task.View.Handle == handle ? &task : nullptr;
    }

    bool NativeDelegated(const std::shared_ptr<HostNativeClaimOwner>& claim,
        AsyncTaskSubmitter submitter, const HostNativeGrantUse& use) const noexcept {
        CostSpan span(Observation.get(), Cost::DelegatedNs);
        CostAdd(Observation.get(), Cost::DelegatedCalls);
        CostVisits visits{Observation.get(), Cost::DelegatedSlots};
        for (const auto& slot : Groups) {
            visits.Visit();
            const auto& group = slot.Record;
            if (!group || group->NativeClaim != claim || group->NativeSettled || group->Submitter != submitter) continue;
            for (const auto& delegated : group->NativeAccess) if (claim->Overlaps(use, delegated)) return true;
        }
        return false;
    }

    void CompleteOwnedUse(GroupRecord& group, TaskRecord& task) noexcept {
        CostSpan span(Observation.get(), Cost::CompleteNs);
        CostAdd(Observation.get(), Cost::CompleteCalls);
        CostVisits visits{Observation.get(), Cost::CompleteSlots};
        if (!task.Payload || task.View.UseExited || !task.View.CallbackReturned || task.View.PendingChildren) return;
        if (group.NativeClaim && std::any_of(Groups.begin(), Groups.end(), [&](const auto& slot) {
                visits.Visit();
                return slot.Record && slot.Record->ParentTask == task.View.Handle &&
                    slot.Record->NativeClaim && !slot.Record->NativeSettled;
            })) return;
        task.View.UseExited = true;
        task.View.StateRevision = Touch();
        task.View.LastStateChange = Clock;
        if (group.PendingTasks) --group.PendingTasks;
        task.ConcurrencyReservation.Reset();
        if (group.ParentTask.IsValid()) {
            auto* parentGroup = Find(group.ParentTask.Group);
            auto* parentTask = FindTask(group.ParentTask);
            if (parentGroup && parentTask) {
                if (parentTask->View.PendingChildren) --parentTask->View.PendingChildren;
                CompleteOwnedUse(*parentGroup, *parentTask);
            }
        }
        Condition.notify_all();
    }

    static HostBorrowIdentity BorrowIdentity(const GroupRecord& group, const TaskRecord& task) noexcept {
        const auto self = task.View.Handle;
        return {task.Native->Identity, group.ExecutionSet, group.PlanGeneration, group.Partition, group.OriginEpoch,
            group.ParentCommand.Host, group.ParentCommand.Slot, group.ParentCommand.Generation,
            group.Owner.Module.Index, group.Owner.Module.Generation, group.Owner.CodeGeneration,
            static_cast<std::uint32_t>(group.World.Kind), group.World.Identity, group.World.Generation,
            self.Group.Provider, self.Group.Index, self.Group.Generation, self.Index, self.Generation, HostBorrowKind::Task};
    }

    bool FinishGuardBorrows(const std::shared_ptr<GroupRecord>& group, AsyncTaskHandle handle) noexcept {
        NativeTaskAccess* native = nullptr;
        HostBorrowIdentity identity;
        {
            auto lock = LockTaskGroupMutex(Mutex);
            auto* task = FindTask(handle);
            if (!task || !task->Native) return true;
            native = task->Native.get(); identity = BorrowIdentity(*group, *task);
        }
        // The running Task record cannot retire before CallbackReturned. No
        // module callback can concurrently reenter this Host-only epilogue.
        for (auto& borrow : native->Borrows) {
            if (borrow.Guard.Id) {
                auto use = native->Grants[borrow.Grant]; use.Mode = borrow.Mode;
                if (!group->NativeClaim->ReleaseTaskGuard(use, group->GuardUses, identity, borrow.Guard)) return false;
            }
            borrow = {};
        }
        return true;
    }

    // Existing group records are the pending-settlement ledger. No new queue:
    // epilogues/Join/Cancel/pump settle closed groups child-first. The strong
    // record owner is released only after both locks have been left.
    void SettleNativeGroups() noexcept {
        CostSpan span(Observation.get(), Cost::SettleNs);
        CostAdd(Observation.get(), Cost::SettleCalls);
        CostVisits visits{Observation.get(), Cost::SettleSlots};
        CostVisits locks{Observation.get(), Cost::SettleLocks};
        if (NativeGroupCount.load(std::memory_order_acquire) == 0) return;
        for (std::size_t round = 0; round < Groups.size(); ++round) {
            CostAdd(Observation.get(), Cost::SettleRounds);
            bool progress = false;
            for (std::size_t index = 0; index < Groups.size();) {
                std::shared_ptr<GroupRecord> group;
                {
                    locks.Visit();
                    auto lock = LockTaskGroupMutex(Mutex);
                    // Skip consecutive ineligible slots with one lock. This
                    // cursor is local to the original bounded scan, not an
                    // index/queue or a second source of settlement authority.
                    while (index < Groups.size()) {
                        visits.Visit();
                        const auto& candidate = Groups[index++].Record;
                        if (!candidate || !candidate->NativeClaim || candidate->NativeSettled || candidate->NativeSettling ||
                            candidate->State == AsyncTaskGroupState::Open || candidate->PendingTasks != 0) continue;
                        candidate->NativeSettling = true;
                        group = candidate;
                        break;
                    }
                }
                if (!group) break;
                // Group state is now closed and no uses can be admitted. Never
                // take publication gate while holding arena Mutex.
                const bool settled = !group->NativeUse.Sequence ||
                    group->NativeClaim->ReleasePhysicalUse(group->NativeUse).IsSuccess();
                if (settled && group->NativeUse.Sequence && group->GuardUses) group->GuardUses->Close();
                {
                    locks.Visit();
                    auto lock = LockTaskGroupMutex(Mutex);
                    if (Find(group->Handle) != group.get()) continue;
                    group->NativeSettling = false;
                    if (!settled) continue; // fail closed; no successful exit gate
                    group->NativeSettled = true;
                    if (Observation) group->CostReady = CostNow();
                    group->StateRevision = Touch();
                    group->LastStateChange = Clock;
                    if (auto* parent = FindTask(group->ParentTask)) {
                        if (auto* parentGroup = Find(group->ParentTask.Group)) CompleteOwnedUse(*parentGroup, *parent);
                    }
                    Condition.notify_all();
                    progress = true;
                }
            }
            if (!progress) break;
        }
    }

    static bool UsesSettled(const GroupRecord& group) noexcept {
        return group.PendingTasks == 0 && group.ExecutingInvocations == 0 && (!group.NativeClaim || group.NativeSettled);
    }

    static Result<void> JoinedResult(GroupRecord& group, bool explicitJoin) noexcept {
        if (explicitJoin) group.ExplicitlyJoined = true;
        if (group.State == AsyncTaskGroupState::Cancelled) {
            return Result<void>::Failure("async.task_group_cancelled", "The TaskGroup completed by cancellation.");
        }
        if (group.State == AsyncTaskGroupState::Failed) {
            return Result<void>::Failure("async.task_group_failed", "At least one CPU Task failed.");
        }
        return Result<void>::Success();
    }

    [[nodiscard]] bool IsQuiesced(
        ModuleGenerationOwner owner,
        AsyncWorldIdentity world) const noexcept {
        return std::any_of(
            Quiesced.begin(), Quiesced.end(), [&](const auto& item) {
                return item.Phase != AsyncQuiescePhase::Aborted &&
                       item.Phase != AsyncQuiescePhase::Retired &&
                       (!item.Owner.IsValid() || item.Owner == owner) &&
                       (!item.World.IsValid() || item.World == world);
            });
    }

    [[nodiscard]] QuiescedOwner* FindQuiesce(
        AsyncQuiesceToken token) noexcept {
        const auto found = std::find_if(
            Quiesced.begin(), Quiesced.end(), [&](auto& item) {
                return item.Token == token;
            });
        return found == Quiesced.end() ? nullptr : &*found;
    }

    [[nodiscard]] bool CanReserve(std::size_t bytes) const noexcept {
        return bytes <= Config.MaxBudgetBytes &&
               BudgetBytes <= Config.MaxBudgetBytes - bytes;
    }

    void AddDiagnostic(
        AsyncTaskDiagnosticKind kind,
        const GroupRecord* group = nullptr,
        const AsyncTaskSnapshot* task = nullptr,
        const AsyncAdmissionBackpressure* admission = nullptr) noexcept {
        AsyncTaskDiagnosticRecord diagnostic;
        diagnostic.Kind = kind;
        diagnostic.ObservedAt = Clock;
        if (group != nullptr) {
            diagnostic.Group = group->Handle;
            diagnostic.Owner = group->Owner;
            diagnostic.World = group->World;
            diagnostic.ParentCommand = group->ParentCommand;
            diagnostic.StateRevision = group->StateRevision;
        }
        if (task != nullptr) diagnostic.Task = task->Handle;
        if (admission != nullptr) diagnostic.Admission = *admission;
        try {
            if (Diagnostics.size() == Config.MaxDiagnostics) {
                Diagnostics.erase(Diagnostics.begin());
            }
            Diagnostics.push_back(diagnostic);
        } catch (...) {
        }
    }

    [[nodiscard]] bool IsAncestor(
        AsyncTaskGroupHandle candidate,
        AsyncTaskGroupHandle group) const noexcept {
        auto current = group;
        while (current.IsValid()) {
            if (current == candidate) return true;
            const auto* record = Find(current);
            if (record == nullptr) return false;
            current = record->ParentGroup;
        }
        return false;
    }

    [[nodiscard]] bool AccessWithinParent(
        const GroupRecord& group,
        const AsyncAccessPartition& partition) const noexcept {
        return std::any_of(
            group.ParentAccess.begin(), group.ParentAccess.end(),
            [&](const auto& parent) {
                return parent.Key == partition.Key &&
                       ModeWithin(partition.Mode, parent.Mode) &&
                       partition.Begin >= parent.Begin &&
                       partition.End <= parent.End;
            });
    }

    enum class TaskClaimResult : std::uint8_t {
        None,
        WaitingPermit,
        WaitingLane,
        Cancelled,
        Invokable,
    };

    void RemoveQueuedTask(const GroupRecord& group) noexcept {
        if (QueuedTasks != 0) --QueuedTasks;
        if (!group.HostRetirementCallback && OrdinaryQueuedTasks != 0) --OrdinaryQueuedTasks;
    }

    // Caller holds Mutex. Only RunDispatcher owns dispatcher slot retirement;
    // helping can observe an empty queue without changing that ownership.
    TaskClaimResult ClaimTaskLocked(
        const std::shared_ptr<GroupRecord>& group,
        AsyncTaskHandle requested,
        AsyncTaskHandle& claimed,
        std::shared_ptr<void>& instance,
        AsyncTaskInvoke& invoke,
        AsyncAdmissionReservation& permit,
        bool& inheritedPermit,
        bool& inheritedLane,
        bool allowInheritedPermit = false) noexcept {
        if (ShuttingDown || Find(group->Handle) != group.get()) {
            return TaskClaimResult::None;
        }

        AsyncTaskSnapshot* taskView = nullptr;
        if (requested.IsValid()) {
            if (requested.Group != group->Handle ||
                requested.Index >= group->TaskRecords.size()) {
                return TaskClaimResult::None;
            }
            auto& task = group->TaskRecords[requested.Index];
            if (task.View.Handle != requested ||
                task.View.State != AsyncTaskState::Queued) {
                return TaskClaimResult::None;
            }
            taskView = &task.View;
        } else {
            for (auto& task : group->TaskRecords) {
                if (task.View.State == AsyncTaskState::Queued) {
                    taskView = &task.View;
                    break;
                }
            }
            if (taskView == nullptr) {
                return TaskClaimResult::None;
            }
        }

        claimed = taskView->Handle;
        auto& task = group->TaskRecords[claimed.Index];
        inheritedLane = allowInheritedPermit && ActiveInvokeLane == this && ActiveTaskContext &&
            ActiveTaskContext->Self == ActiveTask &&
            ActiveTaskGroup.Provider == Provider && IsAncestor(ActiveTaskGroup, group->Handle);
        if (!inheritedLane && ActiveInvokeLanes >= Config.WorkerConcurrency) {
            group->WakeNeeded = true;
            return TaskClaimResult::WaitingLane;
        }
        if (group->Grant.IsValid() && !group->HostRetirementCallback &&
            !group->Lifecycle.IsCancellationRequested()) {
            inheritedPermit = allowInheritedPermit && ActiveExecutionPermit &&
                ActiveExecutionPermit->Ledger == Admission.get() &&
                ActiveExecutionPermit->Owner == group->Owner &&
                ActiveExecutionPermit->Plan == group->Grant.PlanFingerprint &&
                ActiveExecutionPermit->Scope == group->Grant.Scope &&
                IsAncestor(ActiveTaskGroup, group->Handle);
            if (!inheritedPermit) {
                auto acquired = Admission->Reserve(group->Owner, group->Grant,
                    AsyncAdmissionResource::Execution, 1, nullptr, group->ExecutionWake);
                if (!acquired) {
                    if (acquired.GetError().Code() == "async.execution_permit_unavailable")
                        return TaskClaimResult::WaitingPermit;
                    group->Failed = true;
                    MarkCancelling(*group, AsyncCancelReason::Explicit);
                    return TaskClaimResult::Cancelled;
                }
                permit = std::move(acquired).Value();
            }
        }
        if (!group->Lifecycle.TryBeginExecution()) {
            RemoveQueuedTask(*group);
            taskView->State = AsyncTaskState::Cancelled;
            taskView->StateRevision = Touch();
            taskView->LastStateChange = Clock;
            task.View.CallbackReturned = true;
            if (task.Payload) {
                task.Outcome = AsyncTaskOutcome::Cancelled;
                CompleteOwnedUse(*group, task);
            } else {
                if (group->PendingTasks != 0) --group->PendingTasks;
                BudgetBytes -= std::min(BudgetBytes, task.ChargedBudgetBytes);
                task.WorkBudgetReservation.Reset();
                task.ConcurrencyReservation.Reset();
            }
            Condition.notify_all();
            return TaskClaimResult::Cancelled;
        }

        RemoveQueuedTask(*group);
        ++group->ExecutingInvocations;
        if (!inheritedLane) {
            ++ActiveInvokeLanes;
            Physical->OutstandingOwners.fetch_add(1, std::memory_order_relaxed);
        }
        taskView->State = AsyncTaskState::Running;
        if (Observation) {
            CostAdd(Observation.get(), Cost::ClaimCalls);
            CostAdd(Observation.get(), Cost::ClaimQueueNs, CostNow() - task.CostPublished);
        }
        taskView->StateRevision = Touch();
        taskView->LastStateChange = Clock;
        instance = task.Instance;
        invoke = task.Invoke;
        return TaskClaimResult::Invokable;
    }

    void ExecuteClaimedTask(
        const std::shared_ptr<GroupRecord>& group,
        AsyncTaskHandle handle,
        std::shared_ptr<void> instance,
        AsyncTaskInvoke invoke,
        AsyncAdmissionReservation permit,
        bool inheritedPermit, bool inheritedLane) noexcept {
        // Join may help on the parent's thread. The Task's own delegated APIs
        // remain authoritative; inherited callback wrappers belong to its caller.
        HostCallbackExecutionScope callbackExecution;
        struct LaneExit {
            SharedState& State;
            const std::shared_ptr<GroupRecord>& Group;
            const void* Previous;
            bool Borrowed;
            ~LaneExit() {
                ActiveInvokeLane = Previous;
                State.RefundInvokeLane(Group, Borrowed);
            }
        } lane{*this, group, ActiveInvokeLane, inheritedLane};
        ActiveInvokeLane = this;
        const auto previous = ActiveTaskGroup;
        const auto previousTask = ActiveTask;
        const auto previousPermit = ActiveExecutionPermit;
        const ExecutionPermitFrame frame{Admission.get(), group->Owner,
            group->Grant.PlanFingerprint, group->Grant.Scope};
        ActiveExecutionPermit = permit.IsValid() ? &frame : inheritedPermit ? previousPermit : nullptr;
        ActiveTaskGroup = group->Handle;
        ActiveTask = handle;
        const AsyncTaskContext context{
            &group->Lifecycle, &CancellationRequested, handle};
        const auto* previousContext = ActiveTaskContext;
        const auto* previousExecution = ActiveTaskExecution;
        ActiveTaskContext = &context;
        ActiveTaskExecution = &callbackExecution;
        OwnedPayloadState* owned = nullptr;
        {
            auto lock = LockTaskGroupMutex(Mutex);
            if (auto* task = FindTask(handle)) owned = task->Payload.get();
        }
        const auto invokeStart = Observation ? CostNow() : 0;
        const auto outcome = owned && owned->CInvoke ?
            [&] {
                AsyncTaskGroupRuntime view(shared_from_this(), InvocationViewTag{});
                return detail::InvokeStructuredTaskC(view, context, owned->Payload.Object, owned->CInvoke);
            }() :
            owned ? owned->Invoke(owned->Payload.Object, context) :
            (invoke != nullptr && invoke(instance.get(), context) ? AsyncTaskOutcome::Succeeded : AsyncTaskOutcome::Failed);
        if (Observation) {
            CostAdd(Observation.get(), Cost::InvokeCalls);
            CostAdd(Observation.get(), Cost::InvokeNs, CostNow() - invokeStart);
        }
        CostSpan epilogue(Observation.get(), Cost::EpilogueNs);
        const bool succeeded = outcome == AsyncTaskOutcome::Succeeded;
        ActiveTaskContext = previousContext;
        ActiveTaskExecution = previousExecution;
        ActiveTaskGroup = previous;
        ActiveTask = previousTask;
        ActiveExecutionPermit = previousPermit;
        instance.reset();
        if (!FinishGuardBorrows(group, handle)) return; // fail closed; never expose UseExited with a live guard
        // Invoke and the local callable owner have returned to Host.
        static_cast<void>(group->Lifecycle.ConfirmExecutionExited());

        {
            auto lock = LockTaskGroupMutex(Mutex);
            if (Find(group->Handle) != group.get() ||
                handle.Index >= group->TaskRecords.size()) {
                return;
            }
            auto& task = group->TaskRecords[handle.Index];
            if (task.View.Handle != handle ||
                task.View.State != AsyncTaskState::Running) {
                return;
            }
            const bool abandonedChild = [&] {
                CostSpan parentScan(Observation.get(), Cost::ParentNs);
                CostVisits visits{Observation.get(), Cost::ParentSlots};
                return task.Payload && std::any_of(Groups.begin(), Groups.end(),
                [&](const auto& child) {
                    visits.Visit();
                    return child.Record && child.Record->ParentTask == handle &&
                        (child.Record->PendingTasks != 0 || !child.Record->ExplicitlyJoined);
                });
            }();
            if (group->Lifecycle.IsCancellationRequested() || outcome == AsyncTaskOutcome::Cancelled) {
                task.View.State = AsyncTaskState::Cancelled;
                task.Outcome = AsyncTaskOutcome::Cancelled;
                group->HasCancelledTask = true;
            } else if (succeeded && !abandonedChild) {
                task.View.State = AsyncTaskState::Completed;
                task.Outcome = AsyncTaskOutcome::Succeeded;
            } else {
                task.View.State = AsyncTaskState::Failed;
                task.Outcome = AsyncTaskOutcome::Failed;
                group->Failed = true;
                AddDiagnostic(AsyncTaskDiagnosticKind::TaskFailed, group.get(),
                              &task.View);
            }
            task.View.StateRevision = Touch();
            task.View.LastStateChange = Clock;
            task.View.CallbackReturned = true;
            if (task.Payload) {
                CostSpan parentScan(Observation.get(), Cost::ParentNs);
                CostAdd(Observation.get(), Cost::ParentCalls);
                CostVisits visits{Observation.get(), Cost::ParentSlots};
                // A callback cannot abandon running descendants. Close their
                // admissions now, but preserve this record until their use exits.
                for (const auto& child : Groups) {
                    visits.Visit();
                    if (!child.Record || child.Record->ParentTask != handle) continue;
                    for (const auto& descendant : Groups) {
                        visits.Visit();
                        if (descendant.Record && IsAncestor(child.Record->Handle, descendant.Record->Handle))
                            MarkCancelling(*descendant.Record, AsyncCancelReason::Explicit);
                    }
                }
                CompleteOwnedUse(*group, task);
            } else {
                if (group->PendingTasks != 0) --group->PendingTasks;
                BudgetBytes -= std::min(BudgetBytes, task.ChargedBudgetBytes);
                task.WorkBudgetReservation.Reset();
                task.ConcurrencyReservation.Reset();
            }
            Condition.notify_all();
        }
        SettleNativeGroups();
        // Permit wake callbacks may acquire any arena mutex. Never refund it
        // while holding this arena's mutex; the parent stack retains its own.
        permit.Reset();
        if (RetainedCoordinatorAlive.load(std::memory_order_acquire)) {
            BlockedArenas().NotifyRetainedProgress();
        }
    }

    void RefundInvokeLane(const std::shared_ptr<GroupRecord>& group, bool borrowed, bool taskInvocation = true) noexcept {
        {
            auto lock = LockTaskGroupMutex(Mutex);
            if (taskInvocation) --group->ExecutingInvocations;
            if (!borrowed) --ActiveInvokeLanes;
            static_cast<void>(Touch());
            Condition.notify_all();
            NeedsExecutionWake.store(true, std::memory_order_release);
        }
        WakeExecutionGroups();
        if (!borrowed) Physical->OutstandingOwners.fetch_sub(1, std::memory_order_release);
        if (RetainedCoordinatorAlive.load(std::memory_order_acquire)) BlockedArenas().NotifyRetainedProgress();
    }

    // Invoked only by Host notifications outside the ledger lock. Waiting does
    // not own a worker or physical shell; the weak subscription cannot retain
    // an arena. A shell refund retries only explicitly capacity-blocked wakes.
    void WakeExecutionGroup(AsyncTaskGroupHandle handle) noexcept {
        auto lock = LockTaskGroupMutex(Mutex);
        auto* found = Find(handle);
        if (!found || ShuttingDown || found->Lifecycle.IsCancellationRequested()) return;
        auto group = Groups[handle.Index].Record;
        static_cast<void>(Touch());
        Condition.notify_all();
        group->WakeNeeded = false;
        if (!std::any_of(group->TaskRecords.begin(), group->TaskRecords.end(),
                [](const auto& task) { return task.View.State == AsyncTaskState::Queued; })) return;
        if (ActiveInvokeLanes >= Config.WorkerConcurrency) { group->WakeNeeded = true; return; }
        PhysicalCapacity::Slot identity;
        identity.Owner = group->Owner;
        identity.World = group->World;
        identity.ExecutionSet = group->ExecutionSet;
        identity.PlanGeneration = group->PlanGeneration;
        identity.Partition = group->Partition;
        const auto executionLimit = group->HostRetirementCallback ? 1u :
            group->Grant.IsValid() ? group->Grant.MaxExecutingTasks : Config.WorkerConcurrency;
        const auto limit = std::min<std::size_t>(
            std::min(Config.WorkerConcurrency, executionLimit), group->PendingTasks);
        while (group->Dispatchers < limit) {
            const auto shell = Physical->ReserveShell(group->Cleanup.Index, identity);
            if (shell == PhysicalCapacity::None) {
                group->WakeNeeded = true;
                NeedsExecutionWake.store(true, std::memory_order_release);
                return;
            }
            ++group->Dispatchers;
            try {
                Arena.enqueue(Dispatcher(shared_from_this(), group, shell));
                if (Observation) Physical->ObserveEnqueueReturn(shell, CostNow());
            } catch (...) {
                --group->Dispatchers;
                group->Failed = true;
                AddDiagnostic(AsyncTaskDiagnosticKind::TaskFailed, group.get());
                MarkCancelling(*group, AsyncCancelReason::Explicit);
                return;
            }
        }
    }

    void WakeExecutionGroups() noexcept {
        if (!NeedsExecutionWake.exchange(false, std::memory_order_acq_rel)) return;
        for (std::size_t index = 0; index < Groups.size(); ++index) {
            AsyncTaskGroupHandle handle;
            {
                auto lock = LockTaskGroupMutex(Mutex);
                const auto& group = Groups[index].Record;
                if (group && group->WakeNeeded) handle = group->Handle;
                if (group && group->PayloadDropWaiting && ActiveInvokeLanes < Config.WorkerConcurrency) {
                    auto cleanup = SchedulePayloadCleanupLocked(group);
                    if (!cleanup)
                        AddDiagnostic(AsyncTaskDiagnosticKind::RetirementBlocked, group.get());
                }
            }
            if (handle.IsValid()) WakeExecutionGroup(handle);
        }
    }

    enum class PayloadCleanupState { Complete, Pending };
    Result<PayloadCleanupState> SchedulePayloadCleanupLocked(const std::shared_ptr<GroupRecord>& group) noexcept {
        using R = Result<PayloadCleanupState>;
        if (!group->StructuredPayloads || group->PayloadsDropped) return R::Success(PayloadCleanupState::Complete);
        if (group->ReleasingPayloads && (!group->PayloadDropWaiting || !group->PayloadDrop->Retired.load(std::memory_order_acquire)))
            return R::Success(PayloadCleanupState::Pending);
        if (group->PayloadDropWaiting && ActiveInvokeLanes >= Config.WorkerConcurrency)
            return R::Success(PayloadCleanupState::Pending);
        if (std::none_of(group->TaskRecords.begin(), group->TaskRecords.end(),
                [](const auto& task) { return task.Payload && task.Payload->Armed; })) {
            group->PayloadsDropped = true;
            return R::Success(PayloadCleanupState::Complete);
        }
        const bool alreadyClosing = group->ReleasingPayloads;
        try {
            // Normally prepared before any payload is admitted. Only a failed
            // enqueue may need a replacement; failure preserves caller rights.
            if (!group->PayloadDropNode) group->PayloadDropNode = PayloadDropTasks.defer(
                PayloadDropDispatcher{weak_from_this(), group, Physical, group->PayloadDrop});
            if (FailNextTaskDispatcherPublishFlag.exchange(false, std::memory_order_acq_rel)) throw std::bad_alloc{};
            PhysicalCapacity::Slot identity;
            identity.Owner = group->Owner; identity.World = group->World;
            identity.ExecutionSet = group->ExecutionSet; identity.PlanGeneration = group->PlanGeneration;
            identity.Partition = group->Partition;
            const auto shell = Physical->ReserveShell(group->PayloadCleanup.Index, identity);
            if (shell == PhysicalCapacity::None) return R::Failure("async.task_payload_cleanup_capacity",
                "The reserved payload cleanup shell is still in use.");
            group->PayloadDrop->Slot = shell;
            group->PayloadDrop->Retired.store(false, std::memory_order_release);
            group->PayloadDrop->Published.store(true, std::memory_order_release);
            group->ReleasingPayloads = true;
            group->PayloadDropWaiting = false;
            Arena.enqueue(std::move(group->PayloadDropNode));
        } catch (...) {
            // A previously accepted owner remains closed to Reclaim even when
            // rebuilding its cleanup node fails. The original pump retries.
            group->ReleasingPayloads = alreadyClosing;
            group->PayloadDropWaiting = alreadyClosing;
            if (group->PayloadDrop->Published.exchange(false, std::memory_order_acq_rel)) {
                Physical->ReleaseShell(group->PayloadDrop->Slot);
                Physical->OutstandingOwners.fetch_sub(1, std::memory_order_release);
            }
            group->PayloadDrop->Retired.store(true, std::memory_order_release);
            return R::Failure("async.task_payload_cleanup_dispatch_failed",
                "Payload cleanup dispatch failed without calling module Drop on the Host thread.");
        }
        return R::Success(PayloadCleanupState::Pending);
    }

    void RunDispatcher(const std::shared_ptr<GroupRecord>& group, std::size_t shell,
        std::uint64_t enqueuedAt, std::uint64_t enteredAt) noexcept {
        bool firstClaim = true;
        for (;;) {
            std::shared_ptr<void> instance;
            AsyncTaskInvoke invoke = nullptr;
            AsyncTaskHandle claimed;
            AsyncAdmissionReservation permit;
            bool inheritedPermit = false;
            bool inheritedLane = false;
            TaskClaimResult result;
            {
                auto lock = LockTaskGroupMutex(Mutex);
                if (Observation && firstClaim) {
                    const auto lockedAt = CostNow();
                    // Submit/Wake hold this same Mutex across enqueue and the
                    // return timestamp publication. The dispatcher's shell
                    // cannot be recycled until this RunDispatcher returns.
                    const auto returnedAt = Physical->ObservedEnqueueReturn(shell);
                    CostAdd(Observation.get(), Cost::EnqueueNs, returnedAt - enqueuedAt);
                    if (enteredAt >= returnedAt)
                        CostAdd(Observation.get(), Cost::AfterEnqueueNs, enteredAt - returnedAt);
                    else CostAdd(Observation.get(), Cost::DispatchBeforeReturn);
                    CostAdd(Observation.get(), Cost::DispatchEntryToLockNs, lockedAt - enteredAt);
                }
                firstClaim = false;
                result = ClaimTaskLocked(group, {}, claimed, instance, invoke, permit, inheritedPermit, inheritedLane);
                if (result == TaskClaimResult::None || result == TaskClaimResult::WaitingPermit || result == TaskClaimResult::WaitingLane) {
                    // Empty observation and slot return are one linearization
                    // point with Submit. A subsequent Submit must see the slot
                    // available and arrange its own wakeup.
                    --group->Dispatchers;
                    Condition.notify_all();
                }
            }
            SettleNativeGroups();
            if (result == TaskClaimResult::None || result == TaskClaimResult::WaitingPermit || result == TaskClaimResult::WaitingLane) {
                if (const auto hook = TaskDispatcherIdleHook.load(std::memory_order_acquire)) hook();
                return;
            }
            if (result == TaskClaimResult::Invokable) {
                ExecuteClaimedTask(
                    group, claimed, std::move(instance), invoke, std::move(permit), inheritedPermit, inheritedLane);
            }
        }
    }

    bool HelpOneQueuedTask(
        const std::shared_ptr<GroupRecord>& group, std::chrono::steady_clock::time_point deadline) noexcept {
        std::shared_ptr<void> instance;
        AsyncTaskInvoke invoke = nullptr;
        AsyncTaskHandle claimed;
        AsyncAdmissionReservation permit;
        bool inheritedPermit = false;
        bool inheritedLane = false;
        TaskClaimResult result;
        {
            auto lock = LockTaskGroupMutex(Mutex);
            if (std::chrono::steady_clock::now() >= deadline) return false;
            result = ClaimTaskLocked(group, {}, claimed, instance, invoke, permit, inheritedPermit, inheritedLane, true);
        }
        if (result == TaskClaimResult::None || result == TaskClaimResult::WaitingPermit || result == TaskClaimResult::WaitingLane) return false;
        if (result == TaskClaimResult::Invokable) {
            ExecuteClaimedTask(group, claimed, std::move(instance), invoke, std::move(permit), inheritedPermit, inheritedLane);
        }
        SettleNativeGroups();
        return true;
    }

    void FinalizeCancelledTasks(GroupRecord& group) noexcept {
        for (auto& task : group.TaskRecords) {
            if (task.View.State != AsyncTaskState::Queued &&
                task.View.State != AsyncTaskState::Running) {
                continue;
            }
            if (task.View.State == AsyncTaskState::Queued) {
                RemoveQueuedTask(group);
            }
            task.View.State = AsyncTaskState::Cancelled;
            task.View.StateRevision = Touch();
            task.View.LastStateChange = Clock;
            BudgetBytes -= std::min(BudgetBytes, task.ChargedBudgetBytes);
            task.WorkBudgetReservation.Reset();
            task.ConcurrencyReservation.Reset();
        }
        group.PendingTasks = 0;
    }

    void CancelQueuedTasks(GroupRecord& group) noexcept {
        group.WakeNeeded = false;
        Admission->CancelExecutionWait(group.Owner, group.Grant, group.ExecutionWake.get());
        for (auto& task : group.TaskRecords) {
            if (task.View.State != AsyncTaskState::Queued) continue;
            RemoveQueuedTask(group);
            task.View.State = AsyncTaskState::Cancelled;
            task.View.StateRevision = Touch();
            task.View.LastStateChange = Clock;
            task.View.CallbackReturned = true;
            if (task.Payload) {
                task.Outcome = AsyncTaskOutcome::Cancelled;
                CompleteOwnedUse(group, task);
            } else {
                if (group.PendingTasks != 0) --group.PendingTasks;
                BudgetBytes -= std::min(BudgetBytes, task.ChargedBudgetBytes);
                task.WorkBudgetReservation.Reset();
                task.ConcurrencyReservation.Reset();
            }
        }
        Condition.notify_all();
    }

    [[nodiscard]] static bool IsCancellable(
        AsyncTaskGroupState state) noexcept {
        return state == AsyncTaskGroupState::Open ||
               state == AsyncTaskGroupState::Joining ||
               state == AsyncTaskGroupState::Cancelling;
    }

    [[nodiscard]] static bool MatchesRetirementScope(
        const GroupRecord& group,
        ModuleGenerationOwner owner,
        AsyncWorldIdentity world,
        std::uint64_t executionSet,
        std::uint64_t planGeneration,
        std::uint64_t partition) noexcept {
        return (!owner.IsValid() || group.Owner == owner) &&
               (!world.IsValid() || group.World == world) &&
               (executionSet == 0 || group.ExecutionSet == executionSet) &&
               (planGeneration == 0 ||
                group.PlanGeneration == planGeneration) &&
               (partition == 0 || group.Partition == partition);
    }

    void MarkCancelling(
        GroupRecord& group,
        AsyncCancelReason reason) noexcept {
        if (group.HostRetirementCallback || !IsCancellable(group.State)) return;
        if (group.State != AsyncTaskGroupState::Cancelling) {
            group.CancelReason = reason;
            group.State = AsyncTaskGroupState::Cancelling;
            group.StateRevision = Touch();
            group.LastStateChange = Clock;
        }
        group.Lifecycle.RequestCancellation();
        CancelQueuedTasks(group);
    }

    enum class RetirementJoinResult : std::uint8_t {
        Settled,
        Blocked,
        Stale,
    };

    [[nodiscard]] RetirementJoinResult JoinForRetirement(
        const std::shared_ptr<GroupRecord>& group) noexcept {
        SettleNativeGroups();
        const auto deadline = JoinDeadline(Config.MaxJoinNanoseconds);
        auto lock = LockTaskGroupMutex(Mutex);
        if (!WaitTaskGroupUntil(Condition, lock, deadline, [&] {
                return Find(group->Handle) != group.get() ||
                       UsesSettled(*group);
            })) {
            AddDiagnostic(
                AsyncTaskDiagnosticKind::RetirementBlocked, group.get());
            return RetirementJoinResult::Blocked;
        }
        if (Find(group->Handle) != group.get()) {
            return RetirementJoinResult::Stale;
        }
        if (group->Lifecycle.IsCancellationRequested() || group->HasCancelledTask) {
            FinalizeCancelledTasks(*group);
            group->State = AsyncTaskGroupState::Cancelled;
            static_cast<void>(group->Lifecycle.TryFinish(WorkOutcome::Cancelled));
        } else if (group->Failed) {
            group->State = AsyncTaskGroupState::Failed;
            static_cast<void>(group->Lifecycle.TryFinish(WorkOutcome::Failed));
        } else {
            group->State = AsyncTaskGroupState::Completed;
            static_cast<void>(group->Lifecycle.TryFinish(WorkOutcome::Succeeded));
        }
        group->StateRevision = Touch();
        group->LastStateChange = Clock;
        return RetirementJoinResult::Settled;
    }

    bool Shutdown() noexcept {
        // Close and join Host notifications before taking Mutex. This includes
        // callbacks for groups already released from the registry, and prevents
        // a foreign arena's notification from becoming our last state owner.
        {
            auto lock = LockTaskGroupMutex(WakeGate->Mutex);
            WakeGate->Enabled = false;
        }
        {
            auto lock = LockTaskGroupMutex(Mutex);
            if (!ShuttingDown) {
                ShuttingDown = true;
                for (auto& slot : Groups) {
                    if (slot.Record == nullptr) continue;
                    slot.Record->Lifecycle.RequestCancellation();
                    slot.Record->State = AsyncTaskGroupState::Cancelling;
                    CancelQueuedTasks(*slot.Record);
                }
            }
        }
        for (std::size_t index = 0; index < Groups.size(); ++index) {
            std::shared_ptr<GroupRecord> group;
            {
                auto lock = LockTaskGroupMutex(Mutex);
                group = Groups[index].Record;
            }
            if (group != nullptr) group->Tasks.cancel();
        }
        const auto deadline = JoinDeadline(Config.MaxJoinNanoseconds);
        SettleNativeGroups();
        {
            auto lock = LockTaskGroupMutex(Mutex);
            if (!WaitTaskGroupUntil(Condition, lock, deadline, [&] {
                    return std::none_of(
                        Groups.begin(), Groups.end(), [](const auto& slot) {
                            return slot.Record != nullptr &&
                                   !UsesSettled(*slot.Record);
                        });
                })) {
                AddDiagnostic(AsyncTaskDiagnosticKind::RetirementBlocked);
                return false;
            }
        }
        // Physical epilogues own state until after quota refund. Do not drop the
        // retained owner while a last enqueue capture could destruct this arena
        // on its worker thread. A later existing pump retries after notification.
        {
            auto lock = LockTaskGroupMutex(Mutex);
            for (const auto& slot : Groups) {
                if (slot.Record && slot.Record->StructuredPayloads)
                    static_cast<void>(SchedulePayloadCleanupLocked(slot.Record));
            }
            if (std::any_of(Groups.begin(), Groups.end(), [](const auto& slot) {
                    return slot.Record && slot.Record->StructuredPayloads && !slot.Record->PayloadsDropped;
                })) return false;
        }
        if (Physical->OutstandingOwners.load(std::memory_order_acquire) != 0) return false;
        RetainedArenaRegistry::Reservation reservation;
        for (std::size_t index = 0; index < Groups.size(); ++index) {
            std::shared_ptr<GroupRecord> released;
            {
                auto lock = LockTaskGroupMutex(Mutex);
                auto& slot = Groups[index];
                if (!slot.Record) continue;
                if (slot.Record->StructuredPayloads && !slot.Record->PayloadsDropped) return false;
                FinalizeCancelledTasks(*slot.Record);
                slot.Record->State = AsyncTaskGroupState::Cancelled;
                if (slot.Record->NativeClaim) NativeGroupCount.fetch_sub(1, std::memory_order_release);
                released = std::move(slot.Record);
                AdvanceGeneration(slot.Generation);
            }
            // Last plugin destructors and cleanup lease refunds are outside Mutex.
        }
        // Physical owners are gone and every unused deferred node has been
        // destroyed. Only oneTBB's non-module node epilogue can remain. Isolate
        // this wait so a Host retirement thread cannot help unrelated callbacks.
        oneapi::tbb::this_task_arena::isolate([&] { static_cast<void>(PayloadDropTasks.wait()); });
        {
            auto lock = LockTaskGroupMutex(Mutex);
            BudgetBytes = 0;
            QueuedTasks = 0;
            OrdinaryQueuedTasks = 0;
            ReservedCleanupSlots = 0;
            reservation = TakeRetentionReservation();
        }
        if (reservation.IsValid()) BlockedArenas().Release(reservation);
        return true;
    }

    bool ReapRetained() noexcept {
        if (Physical->OutstandingOwners.load(std::memory_order_acquire) != 0) return false;
        {
            auto lock = LockTaskGroupMutex(Mutex);
            if (std::any_of(
                    Groups.begin(), Groups.end(), [](const auto& slot) {
                        return slot.Record != nullptr &&
                               slot.Record->PendingTasks != 0;
                    })) {
                return false;
            }
        }
        return Shutdown();
    }

    const std::uint64_t Provider;
    const std::shared_ptr<CostObservation> Observation = NewRuntimeObservation;
    AsyncTaskGroupRuntimeConfig Config;
    // This owner is acquired before Arena construction and released after
    // Arena destruction, closing construction/finalization races.
    RetainedArenaRuntimeOwner RuntimeOwner;
    oneapi::tbb::task_arena Arena;
    oneapi::tbb::task_group_context PayloadDropContext{oneapi::tbb::task_group_context::isolated};
    oneapi::tbb::task_group PayloadDropTasks{PayloadDropContext};
    std::shared_ptr<AsyncAdmissionLedger> Admission;
    std::shared_ptr<ExecutionWakeGate> WakeGate = std::make_shared<ExecutionWakeGate>();
    std::atomic<bool> NeedsExecutionWake{false};
    std::shared_ptr<PhysicalCapacity> Physical;
    mutable std::mutex Mutex;
    std::condition_variable Condition;
    std::vector<GroupSlot> Groups;
    std::atomic<std::size_t> NativeGroupCount{0};
    std::vector<QuiescedOwner> Quiesced;
    std::vector<AsyncTaskDiagnosticRecord> Diagnostics;
    std::uint64_t Revision = 1;
    std::uint64_t Clock = 1;
    std::uint64_t LastProgress = 1;
    std::uint32_t NextQuiesceIndex = 0;
    std::uint32_t NextQuiesceGeneration = 1;
    std::size_t BudgetBytes = 0;
    std::size_t QueuedTasks = 0;
    std::size_t OrdinaryQueuedTasks = 0;
    std::uint32_t ActiveInvokeLanes = 0;
    std::size_t ReservedCleanupSlots = 0;
    RetainedArenaRegistry::Reservation Retention;
    bool ShuttingDown = false;
    bool ConfigurationValid = true;
};

AsyncTaskGroupRuntime::AsyncTaskGroupRuntime(
    std::uint64_t provider,
    AsyncTaskGroupRuntimeConfig config,
    std::shared_ptr<AsyncAdmissionLedger> admission)
    : _state(std::make_shared<SharedState>(
          provider, config, std::move(admission))) {}

AsyncTaskGroupRuntime::AsyncTaskGroupRuntime(std::shared_ptr<SharedState> state, InvocationViewTag)
    : _state(std::move(state)), _invocationView(true) {}

AsyncTaskGroupRuntime::~AsyncTaskGroupRuntime() {
    if (_invocationView) return;
    auto state = std::move(_state);
    if (state != nullptr) state->RuntimeOwner.BeginRetirement();
    if (state != nullptr && !state->Shutdown()) {
        const auto reservation = [&] {
            auto lock = LockTaskGroupMutex(state->Mutex);
            return state->TakeRetentionReservation();
        }();
        BlockedArenas().Retain(reservation, {
            state,
            [](const std::shared_ptr<void>& opaque) noexcept {
                return std::static_pointer_cast<SharedState>(opaque)
                    ->ReapRetained();
            },
            state->Provider,
        });
    }
    state.reset();
}

AsyncRetainedArenaRegistrySnapshot
AsyncTaskGroupRuntime::RetainedArenaRegistrySnapshot() noexcept {
    return BlockedArenas().Snapshot();
}

Result<void> AsyncTaskGroupRuntime::ConfigureRetainedArenaHostPolicy(
    AsyncRetainedArenaHostPolicy policy) noexcept {
    return BlockedArenas().Configure(policy);
}

void AsyncTaskGroupRuntime::PumpRetainedArenaRegistry() noexcept {
    BlockedArenas().Pump();
}

Result<void> AsyncTaskGroupRuntime::ShutdownHostLifecycle() noexcept {
    return BlockedArenas().Shutdown();
}

Result<void> AsyncTaskGroupRuntime::ShutdownRetainedHostLifecycle() noexcept {
    return BlockedArenas().ShutdownFromRetainedHost();
}

namespace async_task_group_runtime_test {

void FailNextTaskRecordPublish() noexcept {
    FailNextTaskRecordPublishFlag.store(true, std::memory_order_release);
}

void FailNextTaskDispatcherPublish() noexcept {
    FailNextTaskDispatcherPublishFlag.store(true, std::memory_order_release);
}
void SetTaskDispatcherIdleHook(void (*hook)() noexcept) noexcept {
    TaskDispatcherIdleHook.store(hook, std::memory_order_release);
}
void SetTaskDispatcherRefundHook(void (*hook)() noexcept) noexcept {
    TaskDispatcherRefundHook.store(hook, std::memory_order_release);
}
void SetMutexAcquireHook(void (*hook)(const void*)) noexcept {
    MutexAcquireHook.store(hook, std::memory_order_release);
}

void FailNextQuiesceCommit() noexcept {
    FailNextQuiesceCommitFlag.store(true, std::memory_order_release);
}

}  // namespace async_task_group_runtime_test

Result<AsyncTaskGroupHandle> AsyncTaskGroupRuntime::BeginTaskGroup(
    AsyncTaskGroupRequest request) {
    return BeginTaskGroupImpl(std::move(request), false);
}

Result<AsyncTaskGroupHandle> AsyncTaskGroupRuntime::BeginTaskGroupImpl(
    AsyncTaskGroupRequest request, bool retirementCallback) {
    auto state = _state;
    std::shared_ptr<SharedState::GroupRecord> preparedGroup;
    std::shared_ptr<HostNativeClaimOwner> inheritedClaim;
    std::shared_ptr<HostGuardUseSet> guardUses;
    if (request.ParentGroup.IsValid()) {
        auto lock = LockTaskGroupMutex(state->Mutex);
        if (auto* parent = state->Find(request.ParentGroup)) {
            inheritedClaim = parent->NativeClaim; guardUses = parent->GuardUses;
        }
    }
    if (inheritedClaim) {
        if (request.NativeClaim && request.NativeClaim != inheritedClaim)
            return Result<AsyncTaskGroupHandle>::Failure("access.invocation_identity_mismatch", "A child cannot replace its original native admission.");
        request.NativeClaim = inheritedClaim;
    }
    PublicationVisibilityGuard nativeGate(request.NativeClaim ? request.NativeClaim->Gate() : nullptr);
    if (request.NativeClaim && !request.ParentGroup.IsValid()) {
        if (!request.NativeClaim->AdmitsNewUses())
            return Result<AsyncTaskGroupHandle>::Failure("access.invocation_closed", "New Resource delegation is closed.");
        try {
            auto prepared = request.NativeClaim->PrepareGuardUses(request.NativeAccess);
            if (!prepared) return Result<AsyncTaskGroupHandle>::Failure(prepared.GetError());
            guardUses = std::move(prepared).Value();
        } catch (...) {
            return Result<AsyncTaskGroupHandle>::Failure("access.allocation_failed", "Resource delegation preparation failed before group publication.");
        }
    }
    auto lock = LockTaskGroupMutex(state->Mutex);
    if (!state->ConfigurationValid) {
        return Result<AsyncTaskGroupHandle>::Failure(
            "async.task_group_runtime_config_invalid",
            "The WorkerArena retained budget is invalid for the configured Host policy.");
    }
    if (state->ShuttingDown) {
        return Result<AsyncTaskGroupHandle>::Failure(
            "async.task_group_runtime_stopping",
            "The WorkerArena is shutting down.");
    }

    std::uint32_t nestingDepth = 1;
    AsyncTaskHandle parentTask;
    if (request.ParentGroup.IsValid()) {
        const auto* parent = state->Find(request.ParentGroup);
        const bool structuredJoinChild =
            parent != nullptr &&
            parent->State == AsyncTaskGroupState::Joining &&
            ActiveTaskGroup == parent->Handle;
        if (parent == nullptr ||
            (parent->State != AsyncTaskGroupState::Open &&
             !structuredJoinChild) ||
            parent->Lifecycle.IsCancellationRequested()) {
            state->AddDiagnostic(AsyncTaskDiagnosticKind::InvalidIdentity);
            return Result<AsyncTaskGroupHandle>::Failure(
                "async.task_group_parent_stale",
                "A nested TaskGroup requires an open parent group.");
        }
        if (parent->StructuredPayloads) {
            const auto* active = state->FindTask(ActiveTask);
            if (!ActiveTaskContext || !IsCurrentTaskInvocation(*ActiveTaskContext) ||
                !active || !active->Payload || ActiveTask.Group != parent->Handle ||
                active->View.State != AsyncTaskState::Running || request.CommandInvocation != 0) {
                return Result<AsyncTaskGroupHandle>::Failure("async.task_parent_invocation_invalid",
                    "Structured child groups require the active parent Task invocation.");
            }
            request.StructuredPayloads = true;
            parentTask = ActiveTask;
            if (parent->NativeClaim != request.NativeClaim || (request.NativeClaim &&
                std::any_of(request.NativeAccess.begin(), request.NativeAccess.end(), [&](const auto& use) {
                    return !active->Native || std::none_of(active->Native->Grants.begin(), active->Native->Grants.end(),
                        [&](const auto& own) { return own.Grant == use.Grant && ModeWithin(use.Mode, own.Mode); });
                })))
                return Result<AsyncTaskGroupHandle>::Failure("access.mode_denied", "A child can delegate only the actual Task's captured grants.");
            if (request.NativeClaim && active->Native) {
                for (const auto& use : request.NativeAccess) for (const auto& borrow : active->Native->Borrows) {
                    if (!borrow.Sequence) continue;
                    auto other = active->Native->Grants[borrow.Grant]; other.Mode = borrow.Mode;
                    if (request.NativeClaim->Overlaps(use, other) &&
                        (use.Mode == CommandAccessMode::Write || other.Mode == CommandAccessMode::Write))
                        return Result<AsyncTaskGroupHandle>::Failure("access.borrow_busy", "Release the parent Task batch before delegation.");
                }
            }
            if (std::any_of(request.ParentAccess.begin(), request.ParentAccess.end(), [&](const auto& access) {
                    return !std::any_of(active->View.Access.begin(), active->View.Access.end(), [&](const auto& self) {
                        return self.Key == access.Key && ModeWithin(access.Mode, self.Mode) &&
                            access.Begin >= self.Begin && access.End <= self.End;
                    });
                })) {
                return Result<AsyncTaskGroupHandle>::Failure("async.task_child_access_outside_self",
                    "A child group must be a subset of its submitting Task, not the parent group.");
            }
        } else if (request.StructuredPayloads) {
            return Result<AsyncTaskGroupHandle>::Failure("async.task_parent_contract_mismatch",
                "A structured child cannot inherit an internal callable-only group.");
        }
        const bool conflictingIdentity =
            (request.Owner.IsValid() && request.Owner != parent->Owner) ||
            (request.World.IsValid() && request.World != parent->World) ||
            (request.ParentCommand.IsValid() &&
             request.ParentCommand != parent->ParentCommand) ||
            (request.ParentWork.IsValid() &&
             request.ParentWork != parent->ParentWork) ||
            (request.ExecutionSet != 0 &&
             request.ExecutionSet != parent->ExecutionSet) ||
            (request.PlanGeneration != 0 &&
             request.PlanGeneration != parent->PlanGeneration) ||
            (request.Partition != 0 &&
             request.Partition != parent->Partition) ||
            (request.OriginEpoch != 0 &&
             request.OriginEpoch != parent->OriginEpoch) ||
            ((request.Grant.PlanFingerprint != 0 ||
              request.Grant.Scope.IsValid()) &&
             request.Grant != parent->Grant);
        if (conflictingIdentity) {
            state->AddDiagnostic(
                AsyncTaskDiagnosticKind::InvalidIdentity, parent);
            return Result<AsyncTaskGroupHandle>::Failure(
                "async.task_group_parent_identity_mismatch",
                "A nested TaskGroup cannot change inherited owner, World, Command, or WorkToken.");
        }
        request.Owner = parent->Owner;
        request.World = parent->World;
        request.ParentCommand = parent->ParentCommand;
        request.ParentWork = parent->ParentWork;
        request.ParentAffinity = parent->ParentAffinity;
        request.ParentPlacement = parent->ParentPlacement;
        if (request.ExecutionSet == 0) request.ExecutionSet = parent->ExecutionSet;
        if (request.PlanGeneration == 0) {
            request.PlanGeneration = parent->PlanGeneration;
        }
        if (request.Partition == 0) request.Partition = parent->Partition;
        if (request.OriginEpoch == 0) {
            request.OriginEpoch = parent->OriginEpoch;
        }
        if (request.ParentAccess.empty() && !request.StructuredPayloads) {
            request.ParentAccess = parent->ParentAccess;
        } else if (std::any_of(
                       request.ParentAccess.begin(),
                       request.ParentAccess.end(),
                       [&](const auto& partition) {
                           return !partition.IsValid() ||
                                  !state->AccessWithinParent(
                                      *parent, partition);
                       })) {
            state->AddDiagnostic(
                AsyncTaskDiagnosticKind::PartitionOutsideParent, parent);
            return Result<AsyncTaskGroupHandle>::Failure(
                "async.task_group_parent_partition_invalid",
                "A nested TaskGroup access domain must be within its parent group.");
        }
        if (!request.CodeLifetime) request.CodeLifetime = parent->CodeLifetime;
        if (request.Grant.PlanFingerprint == 0 &&
            !request.Grant.Scope.IsValid()) {
            request.Grant = parent->Grant;
        }
        nestingDepth = parent->NestingDepth + 1;
    }

    if (request.StructuredPayloads && !parentTask.IsValid() && request.CommandInvocation == 0) {
        return Result<AsyncTaskGroupHandle>::Failure("async.task_command_invocation_missing",
            "A structured root requires an authenticated Host command invocation.");
    }

    if ((!request.NativeClaim && !request.NativeAccess.empty()) || (request.NativeClaim &&
        (!request.StructuredPayloads || !request.NativeClaim->AdmitsNewUses() || request.NativeAccess.size() > 64 ||
        (!parentTask.IsValid() && request.CommandInvocation != request.NativeClaim->Identity()))))
        return Result<AsyncTaskGroupHandle>::Failure("access.invocation_closed", "Native group admission requires its live original authority.");
    if (request.NativeClaim) {
        if (!request.NativeClaim->Matches(request.ParentCommand, request.Owner, request.World,
                request.ExecutionSet, request.PlanGeneration, request.Partition, request.OriginEpoch))
            return Result<AsyncTaskGroupHandle>::Failure("access.invocation_identity_mismatch", "Group identity must match the original native admission.");
        for (const auto& use : request.NativeAccess) {
            if (!request.NativeClaim->Covers(use))
                return Result<AsyncTaskGroupHandle>::Failure("access.mode_denied", "The native group exceeds its original grant.");
            for (const auto& slot : state->Groups) {
                const auto& other = slot.Record;
                if (!other || other->NativeClaim != request.NativeClaim || other->NativeSettled ||
                    other->Submitter != AsyncTaskSubmitter{request.CommandInvocation, parentTask}) continue;
                for (const auto& delegated : other->NativeAccess)
                    if (request.NativeClaim->Overlaps(use, delegated) &&
                        (use.Mode == CommandAccessMode::Write || delegated.Mode == CommandAccessMode::Write))
                        return Result<AsyncTaskGroupHandle>::Failure("access.range_delegated", "A sibling group already owns the conflicting range.");
            }
        }
    }

    const bool grantSupplied = request.Grant.PlanFingerprint != 0 ||
        request.Grant.Scope.IsValid();
    if (request.StructuredPayloads && !request.Grant.IsValid()) {
        return Result<AsyncTaskGroupHandle>::Failure("async.task_grant_required",
            "Structured payload ownership requires a complete immutable Host grant.");
    }
    if (grantSupplied && request.Grant.Scope != request.World) {
        state->AddDiagnostic(AsyncTaskDiagnosticKind::InvalidIdentity);
        return Result<AsyncTaskGroupHandle>::Failure(
            "async.task_group_grant_scope_mismatch",
            "The TaskGroup scope does not match its immutable Host grant.");
    }
    if (!request.Owner.IsValid() || !request.World.IsValid() ||
        !request.ParentCommand.IsValid() || !request.CodeLifetime ||
        request.ExecutionSet == 0 || request.PlanGeneration == 0 ||
        request.Partition == 0 || request.OriginEpoch == 0 ||
        std::any_of(
            request.ParentAccess.begin(), request.ParentAccess.end(),
            [](const auto& access) { return !access.IsValid(); })) {
        state->AddDiagnostic(AsyncTaskDiagnosticKind::InvalidIdentity);
        return Result<AsyncTaskGroupHandle>::Failure(
            "async.task_group_identity_invalid",
            "A TaskGroup requires bounded nesting and exact owner, World, parent Command, lifetime, and access domain.");
    }
    std::size_t chargedBudgetBytes = 0;
    if (!TryComputeAsyncHostWorkCharge(
            AsyncHostWorkChargeKind::TaskGroup,
            request.BudgetBytes,
            chargedBudgetBytes)) {
        return Result<AsyncTaskGroupHandle>::Failure(
            "async.task_group_charge_overflow",
            "The TaskGroup base charge and declared state bytes overflow the Host byte domain.");
    }
    if (retirementCallback) {
        // Admission includes a reusable cleanup task. Normal work cannot spend
        // its bytes or queue/concurrency capacity after Arm transfers ownership.
        if (chargedBudgetBytes > std::numeric_limits<std::size_t>::max() - AsyncHostTaskBaseChargeBytes) {
            return Result<AsyncTaskGroupHandle>::Failure("async.source_cleanup_charge_overflow",
                "Source cleanup task charge overflows the Host byte domain.");
        }
        chargedBudgetBytes += AsyncHostTaskBaseChargeBytes;
        if (state->OrdinaryQueuedTasks >= state->Config.MaxQueuedTasks ||
            state->ReservedCleanupSlots >= state->Config.MaxQueuedTasks - state->OrdinaryQueuedTasks) {
            return Result<AsyncTaskGroupHandle>::Failure("async.source_cleanup_queue_exhausted",
                "No bounded queue slot can be reserved for source cleanup.");
        }
    }
    if (grantSupplied) {
        AsyncAdmissionBackpressure backpressure;
        auto nesting = state->Admission->ValidateNesting(
            request.Owner, request.Grant, nestingDepth - 1, &backpressure);
        if (!nesting) {
            state->AddDiagnostic(
                AsyncTaskDiagnosticKind::Backpressure, nullptr, nullptr,
                backpressure.IsValid() ? &backpressure : nullptr);
            return Result<AsyncTaskGroupHandle>::Failure(nesting.GetError());
        }
    } else if (nestingDepth > state->Config.MaxNestingDepth) {
        state->AddDiagnostic(AsyncTaskDiagnosticKind::Backpressure);
        return Result<AsyncTaskGroupHandle>::Failure(
            "async.task_group_nesting_exhausted",
            "The WorkerArena TaskGroup nesting limit is exhausted.");
    }
    if (!retirementCallback && state->IsQuiesced(request.Owner, request.World)) {
        state->AddDiagnostic(AsyncTaskDiagnosticKind::Quiesced);
        return Result<AsyncTaskGroupHandle>::Failure(
            "async.task_group_quiesced",
            "TaskGroup admission is closed for this owner and World.");
    }
    AsyncAdmissionReservation grantReservation;
    AsyncAdmissionReservation cleanupConcurrency;
    if (grantSupplied) {
        AsyncAdmissionBackpressure backpressure;
        auto reserved = state->Admission->Reserve(
            request.Owner, request.Grant,
            AsyncAdmissionResource::WorkBytes,
            chargedBudgetBytes, &backpressure);
        if (!reserved) {
            state->AddDiagnostic(
                AsyncTaskDiagnosticKind::Backpressure, nullptr, nullptr,
                backpressure.IsValid() ? &backpressure : nullptr);
            return Result<AsyncTaskGroupHandle>::Failure(reserved.GetError());
        }
        grantReservation = std::move(reserved).Value();
        if (retirementCallback) {
            auto concurrency = state->Admission->Reserve(request.Owner, request.Grant,
                AsyncAdmissionResource::Concurrency, 1, &backpressure);
            if (!concurrency) return Result<AsyncTaskGroupHandle>::Failure(concurrency.GetError());
            cleanupConcurrency = std::move(concurrency).Value();
        }
    }
    if (!state->CanReserve(chargedBudgetBytes)) {
        state->AddDiagnostic(AsyncTaskDiagnosticKind::Backpressure);
        return Result<AsyncTaskGroupHandle>::Failure(
            "async.task_group_budget_exhausted",
            "The bounded WorkerArena budget is exhausted.");
    }
    const auto slot = std::find_if(
        state->Groups.begin(), state->Groups.end(),
        [](const auto& item) { return item.Generation != 0 && item.Record == nullptr; });
    if (slot == state->Groups.end()) {
        state->AddDiagnostic(AsyncTaskDiagnosticKind::Backpressure);
        return Result<AsyncTaskGroupHandle>::Failure(
            "async.task_group_capacity_exhausted",
            "The bounded TaskGroup registry is full.");
    }

    bool reservedRetention = false;
    if ((retirementCallback || request.StructuredPayloads) && !state->Retention.IsValid()) {
        if (state->EnsureRetentionReservation() != RetainedArenaRegistry::ReserveResult::Success) {
            return Result<AsyncTaskGroupHandle>::Failure("async.source_cleanup_retention_exhausted",
                "Source cleanup cannot reserve retained WorkerArena capacity.");
        }
        reservedRetention = true;
    }
    Error nativePreparationFailure;
    try {
        const auto index =
            static_cast<std::uint32_t>(slot - state->Groups.begin());
        const AsyncTaskGroupHandle handle{
            index, slot->Generation, state->Provider};
        auto& group = preparedGroup;
        group = std::make_shared<SharedState::GroupRecord>();
        group->NativeClaim = request.NativeClaim;
        group->GuardUses = guardUses;
        if (group->NativeClaim) {
            auto budget = group->NativeClaim->ReserveStorage(sizeof(HostNativeUseToken) +
                sizeof(group->NativeClaim) + sizeof(group->GuardUses) + sizeof(group->NativeAccess) + request.NativeAccess.size() * sizeof(HostNativeGrantUse));
            if (!budget) { nativePreparationFailure = budget.GetError(); throw std::bad_alloc{}; }
            group->NativeBudget = std::move(budget).Value();
            group->NativeAccess.assign(request.NativeAccess.begin(), request.NativeAccess.end());
        }
        auto executionWake = std::make_shared<SharedState::GroupExecutionWake>();
        executionWake->State = state;
        executionWake->Gate = state->WakeGate;
        executionWake->Group = handle;
        group->ExecutionWake = std::move(executionWake);
        if (retirementCallback) {
            const auto cleanup = state->Physical->ReserveCleanup();
            if (cleanup == SharedState::PhysicalCapacity::None) {
                if (reservedRetention && state->CanReleaseRetention()) {
                    const auto reservation = state->TakeRetentionReservation();
                    if (reservation.IsValid()) BlockedArenas().Release(reservation);
                }
                return Result<AsyncTaskGroupHandle>::Failure("async.source_cleanup_shell_exhausted",
                    "All physical cleanup reservations are still owned by admitted or retiring sources.");
            }
            group->Cleanup.Capacity = state->Physical;
            group->Cleanup.Index = cleanup;
        }
        if (request.StructuredPayloads) {
            const auto cleanup = state->Physical->ReserveCleanup();
            if (cleanup == SharedState::PhysicalCapacity::None) throw std::bad_alloc{};
            group->PayloadCleanup.Capacity = state->Physical;
            group->PayloadCleanup.Index = cleanup;
            group->PayloadDrop = std::make_shared<SharedState::PayloadDropTicket>();
            state->Arena.initialize();
            group->PayloadDropNode = state->PayloadDropTasks.defer(SharedState::PayloadDropDispatcher{
                state, group, state->Physical, group->PayloadDrop});
        }
        group->Handle = handle;
        group->Owner = request.Owner;
        group->World = request.World;
        group->ParentCommand = request.ParentCommand;
        group->ParentWork = request.ParentWork;
        group->ParentGroup = request.ParentGroup;
        group->ParentTask = parentTask;
        group->StructuredPayloads = request.StructuredPayloads;
        group->Submitter = AsyncTaskSubmitter{request.CommandInvocation, parentTask};
        group->ParentAffinity = request.ParentAffinity;
        group->ParentPlacement = request.ParentPlacement;
        group->ParentAccess = std::move(request.ParentAccess);
        group->NestingDepth = nestingDepth;
        group->BudgetBytes = request.BudgetBytes;
        group->ChargedBudgetBytes = chargedBudgetBytes;
        group->ExecutionSet = request.ExecutionSet;
        group->PlanGeneration = request.PlanGeneration;
        group->Partition = request.Partition;
        group->OriginEpoch = request.OriginEpoch;
        group->CodeLifetime = std::move(request.CodeLifetime);
        group->Grant = request.Grant;
        group->HostRetirementCallback = retirementCallback;
        group->WorkBudgetReservation = std::move(grantReservation);
        group->CleanupConcurrencyReservation = std::move(cleanupConcurrency);
        group->TaskRecords.reserve(retirementCallback ? 1 : state->Config.MaxTasksPerGroup);
        if (group->NativeClaim && !parentTask.IsValid()) {
            auto retained = group->NativeClaim->RetainPhysicalUse();
            if (!retained) { nativePreparationFailure = retained.GetError(); throw std::bad_alloc{}; }
            group->NativeUse = retained.Value();
        }
        // All fallible owner callbacks/occupations are prepared before locking
        // providers. Destruction on rejection occurs after this guard unwinds.
        HostAdmissionGuard admission(group->NativeClaim ? group->NativeClaim->AdmissionRoutes() :
            std::span<const HostAdmissionRoute>{});
        if (!admission.Active()) {
            nativePreparationFailure = {"access.invocation_closed", "Resource Host closed before group publication."};
            throw std::bad_alloc{};
        }
        group->StateRevision = state->Touch();
        group->LastStateChange = state->Clock;
        slot->Record = std::move(group);
        if (slot->Record->NativeClaim) state->NativeGroupCount.fetch_add(1, std::memory_order_release);
        state->BudgetBytes += chargedBudgetBytes;
        if (retirementCallback) ++state->ReservedCleanupSlots;
        return Result<AsyncTaskGroupHandle>::Success(handle);
    } catch (...) {
        // The unpublished group is absent from settlement scans. Return its
        // root token exactly once after admission guard destruction; inherited
        // child occupations still belong to the parent and must remain open.
        if (preparedGroup && preparedGroup->NativeClaim && preparedGroup->NativeUse.Sequence) {
            static_cast<void>(preparedGroup->NativeClaim->ReleasePhysicalUse(preparedGroup->NativeUse));
            preparedGroup->NativeUse = {};
        }
        if (reservedRetention) {
            auto reservation = state->TakeRetentionReservation();
            if (reservation.IsValid()) BlockedArenas().Release(reservation);
        }
        if (!nativePreparationFailure.Code().empty())
            return Result<AsyncTaskGroupHandle>::Failure(nativePreparationFailure);
        return Result<AsyncTaskGroupHandle>::Failure(
            "async.task_group_allocation_failed",
            "The Host could not retain TaskGroup state.");
    }
}

Result<AsyncTaskHandle> AsyncTaskGroupRuntime::Submit(
    AsyncTaskGroupHandle handle,
    AsyncTaskRequest incoming) {
    auto state = _state;
    // This owner must outlive both rejected records and request arguments.
    // A callable/control-block destructor can retire the registry group while
    // returning through foreign code. Move the parameter into a local declared
    // after the group, so reverse destruction keeps its code pin to that return.
    std::shared_ptr<SharedState::GroupRecord> group;
    AsyncTaskRequest request = std::move(incoming);
    std::shared_ptr<void> rejectedInstance;
    std::unique_ptr<SharedState::NativeTaskAccess> nativePrepared;
    AsyncTaskHandle taskHandle;
    {
        auto lock = LockTaskGroupMutex(state->Mutex);
        if (state->Find(handle)) group = state->Groups[handle.Index].Record;
    }
    PublicationVisibilityGuard nativeGate(group && group->NativeClaim ? group->NativeClaim->Gate() : nullptr);
    {
        auto lock = LockTaskGroupMutex(state->Mutex);
        auto* found = state->Find(handle);
        if (found == nullptr || found != group.get()) {
            state->AddDiagnostic(AsyncTaskDiagnosticKind::InvalidIdentity);
            return Result<AsyncTaskHandle>::Failure(
                "async.task_group_handle_stale",
                "The TaskGroup handle does not identify a live Host record.");
        }
        group = state->Groups[handle.Index].Record;
        if (group->State != AsyncTaskGroupState::Open ||
            group->Lifecycle.IsCancellationRequested() ||
            (!group->HostRetirementCallback && state->IsQuiesced(group->Owner, group->World))) {
            state->AddDiagnostic(AsyncTaskDiagnosticKind::Quiesced, group.get());
            return Result<AsyncTaskHandle>::Failure(
                "async.task_group_admission_closed",
                "Task submission is closed by Join, cancellation, or Quiesce.");
        }
        const bool owned = group->StructuredPayloads;
        const bool ownedShape = !request.Instance && !request.Invoke &&
            ((request.OwnedInvoke != nullptr) != (request.CInvoke != nullptr)) &&
            request.BudgetBytes == 0 && ((request.Payload.Object && request.Payload.Drop) ||
            (!request.Payload.Object && !request.Payload.Drop && request.Payload.BudgetBytes == 0));
        const bool internalShape = request.Instance && request.Invoke && !request.OwnedInvoke && !request.CInvoke &&
            !request.Payload.Object && !request.Payload.Drop && request.Payload.BudgetBytes == 0;
        if (!(owned ? ownedShape : internalShape) ||
            std::any_of(
                request.Access.begin(), request.Access.end(),
                [](const auto& access) { return !access.IsValid(); })) {
            state->AddDiagnostic(
                AsyncTaskDiagnosticKind::InvalidIdentity, group.get());
            return Result<AsyncTaskHandle>::Failure(
                "async.task_invalid",
                "A CPU Task requires an invocation target and valid frozen access partitions.");
        }
        if ((!group->NativeClaim && !request.NativeAccess.empty()) || request.NativeAccess.size() > 64)
            return Result<AsyncTaskHandle>::Failure("access.grant_not_admitted", "Task grants require a bounded original native group.");
        if (group->NativeClaim) {
            if (!group->NativeClaim->AdmitsNewUses())
                return Result<AsyncTaskHandle>::Failure("access.invocation_closed", "The provider closed new native Task admission.");
            for (const auto& use : request.NativeAccess) {
                if (!group->NativeClaim->Covers(use) || std::none_of(group->NativeAccess.begin(), group->NativeAccess.end(),
                    [&](const auto& own) { return own.Grant == use.Grant && ModeWithin(use.Mode, own.Mode); }))
                    return Result<AsyncTaskHandle>::Failure("access.mode_denied", "Task access exceeds the immutable delegated subset.");
                for (const auto& task : group->TaskRecords) {
                    if (!task.Native || task.View.UseExited) continue;
                    for (const auto& other : task.Native->Grants)
                        if (group->NativeClaim->Overlaps(use, other) &&
                            (use.Mode == CommandAccessMode::Write || other.Mode == CommandAccessMode::Write))
                            return Result<AsyncTaskHandle>::Failure("access.range_delegated", "A live sibling Task owns the conflicting native range.");
                }
            }
            // Empty delegation retains the group's source identity, not a Task
            // access ledger. The admission/identity checks above still apply.
            if (!request.NativeAccess.empty()) {
                const auto bytes = sizeof(SharedState::NativeTaskAccess) + request.NativeAccess.size() * sizeof(HostNativeGrantUse);
                auto reserved = group->NativeClaim->ReserveStorage(bytes);
                if (!reserved) return Result<AsyncTaskHandle>::Failure(reserved.GetError());
                try {
                    nativePrepared = std::make_unique<SharedState::NativeTaskAccess>();
                    nativePrepared->Budget = std::move(reserved).Value();
                    nativePrepared->Grants.assign(request.NativeAccess.begin(), request.NativeAccess.end());
                    nativePrepared->Identity = AllocateHostInvocationIdentity();
                    if (!nativePrepared->Identity)
                        return Result<AsyncTaskHandle>::Failure("access.invocation_identity_exhausted", "Native Task authority identities are exhausted.");
                    CostAdd(state->Observation.get(), Cost::NativeAccessAllocations);
                    CostAdd(state->Observation.get(), Cost::NativeAccessReservedBytes, bytes);
                } catch (...) {
                    return Result<AsyncTaskHandle>::Failure("access.allocation_failed", "Native Task authority allocation failed before payload transfer.");
                }
            }
        }
        if (owned && group->ParentTask.IsValid() && (!ActiveTaskContext ||
            !IsCurrentTaskInvocation(*ActiveTaskContext) || ActiveTask != group->ParentTask)) {
            return Result<AsyncTaskHandle>::Failure("async.task_submitter_mismatch",
                "Only the creating Task invocation may submit into its child group.");
        }
        auto* parentTask = state->FindTask(group->ParentTask);
        if (owned && group->ParentTask.IsValid() && (!parentTask || parentTask->View.CallbackReturned ||
            parentTask->View.PendingChildren == std::numeric_limits<std::size_t>::max())) {
            return Result<AsyncTaskHandle>::Failure("async.task_parent_not_running",
                "The parent Task no longer admits descendants.");
        }
        if (owned && request.Payload.Object) {
            for (const auto& slot : state->Groups) {
                if (!slot.Record) continue;
                for (const auto& record : slot.Record->TaskRecords) {
                    if (record.Payload && record.Payload->Armed && record.Payload->Payload.Object == request.Payload.Object)
                        return Result<AsyncTaskHandle>::Failure("async.task_payload_already_owned",
                            "The Host already owns this payload object.");
                }
            }
        }
        if (request.RequiresSchedulerThread) {
            return Result<AsyncTaskHandle>::Failure(
                "async.task_scheduler_thread_dependency",
                "WorkerArena tasks cannot require the SchedulerThread.");
        }
        if (std::any_of(
                request.Access.begin(), request.Access.end(),
                [&](const auto& access) {
                    return !state->AccessWithinParent(*group, access);
                })) {
            state->AddDiagnostic(
                AsyncTaskDiagnosticKind::PartitionOutsideParent, group.get());
            return Result<AsyncTaskHandle>::Failure(
                "async.task_partition_outside_parent",
                "A Task access partition exceeds its parent Command domain.");
        }
        for (const auto& existing : group->TaskRecords) {
            for (const auto& left : existing.View.Access) {
                for (const auto& right : request.Access) {
                    if (Overlaps(left, right) &&
                        (left.Mode == CommandAccessMode::Write ||
                         right.Mode == CommandAccessMode::Write)) {
                        state->AddDiagnostic(
                            AsyncTaskDiagnosticKind::PartitionConflict,
                            group.get(), &existing.View);
                        return Result<AsyncTaskHandle>::Failure(
                            "async.task_partition_conflict",
                            "Task access partitions overlap without an explicit local order.");
                    }
                }
            }
        }
        std::size_t chargedBudgetBytes = 0;
        if (!TryComputeAsyncHostWorkCharge(
                AsyncHostWorkChargeKind::Task,
                owned ? request.Payload.BudgetBytes : request.BudgetBytes,
                chargedBudgetBytes)) {
            return Result<AsyncTaskHandle>::Failure(
                "async.task_charge_overflow",
                "The Task base charge and declared payload overflow the Host byte domain.");
        }
        const auto dispatcherLimit = group->HostRetirementCallback ? 1u :
            std::min(state->Config.WorkerConcurrency,
                group->Grant.IsValid() ? group->Grant.MaxAdmittedTasks : state->Config.WorkerConcurrency);
        const bool needsDispatcher = group->Dispatchers < dispatcherLimit &&
            group->Dispatchers <= group->PendingTasks;
        // Reserve before cleanup clears its reusable record. Rejection cannot
        // change callback generation, old records, revision or module ledgers.
        std::optional<SharedState::Dispatcher> dispatcher;
        if (needsDispatcher) {
            SharedState::PhysicalCapacity::Slot identity;
            identity.Owner = group->Owner;
            identity.World = group->World;
            identity.ExecutionSet = group->ExecutionSet;
            identity.PlanGeneration = group->PlanGeneration;
            identity.Partition = group->Partition;
            const auto shell = state->Physical->ReserveShell(group->Cleanup.Index, identity);
            if (shell == SharedState::PhysicalCapacity::None) {
                state->AddDiagnostic(AsyncTaskDiagnosticKind::Backpressure, group.get());
                return Result<AsyncTaskHandle>::Failure("async.task_shell_backpressure",
                    "The Host physical dispatcher capacity is exhausted.");
            }
            dispatcher.emplace(state, group, shell);
        }
        if (group->HostRetirementCallback) {
            if (request.BudgetBytes != 0 || !request.Access.empty()) {
                return Result<AsyncTaskHandle>::Failure("async.source_callback_payload_invalid",
                    "Reserved source callbacks cannot carry business payload or access partitions.");
            }
            if (group->PendingTasks != 0) {
                return Result<AsyncTaskHandle>::Failure("async.source_callback_in_flight",
                    "The source already has an in-flight Host callback.");
            }
            if (group->CallbackGeneration == 0) {
                return Result<AsyncTaskHandle>::Failure("async.source_callback_identity_exhausted",
                    "Source callback identities are exhausted.");
            }
            // Source owner holds another strong reference; this cannot destroy
            // a plugin instance under Mutex. Public task groups never recycle.
            group->TaskRecords.clear();
            chargedBudgetBytes = 0; // reserved with the Host cleanup group
        }
        if (group->TaskRecords.size() == state->Config.MaxTasksPerGroup ||
            (!group->HostRetirementCallback &&
             (state->OrdinaryQueuedTasks >= state->Config.MaxQueuedTasks - state->ReservedCleanupSlots ||
              !state->CanReserve(chargedBudgetBytes)))) {
            state->AddDiagnostic(
                AsyncTaskDiagnosticKind::Backpressure, group.get());
            return Result<AsyncTaskHandle>::Failure(
                "async.task_backpressure",
                "The bounded TaskGroup task, queue, or byte budget is exhausted.");
        }
        AsyncAdmissionReservation workReservation;
        AsyncAdmissionReservation concurrencyReservation;
        std::unique_ptr<SharedState::OwnedPayloadState> payload;
        if (owned) {
            try {
                payload = std::make_unique<SharedState::OwnedPayloadState>();
                payload->State = state;
                payload->Payload = request.Payload;
                payload->Invoke = request.OwnedInvoke;
                payload->CInvoke = request.CInvoke;
            } catch (...) {
                return Result<AsyncTaskHandle>::Failure("async.task_payload_record_allocation_failed",
                    "The Host could not prepare payload ownership; the caller retains it.");
            }
        }
        if (group->Grant.IsValid() && !group->HostRetirementCallback) {
            AsyncAdmissionBackpressure backpressure;
            auto workReserved = state->Admission->Reserve(
                group->Owner, group->Grant,
                AsyncAdmissionResource::WorkBytes,
                owned ? AsyncHostTaskBaseChargeBytes : chargedBudgetBytes, &backpressure);
            if (!workReserved) {
                state->AddDiagnostic(
                    AsyncTaskDiagnosticKind::Backpressure, group.get(), nullptr,
                    backpressure.IsValid() ? &backpressure : nullptr);
                return Result<AsyncTaskHandle>::Failure(workReserved.GetError());
            }
            workReservation = std::move(workReserved).Value();
            if (owned && request.Payload.BudgetBytes) {
                auto payloadReserved = state->Admission->Reserve(group->Owner, group->Grant,
                    AsyncAdmissionResource::WorkBytes, request.Payload.BudgetBytes, &backpressure);
                if (!payloadReserved) return Result<AsyncTaskHandle>::Failure(payloadReserved.GetError());
                payload->PayloadReservation = std::move(payloadReserved).Value();
            }
            backpressure = {};
            auto concurrencyReserved = state->Admission->Reserve(
                group->Owner, group->Grant,
                AsyncAdmissionResource::Concurrency, 1, &backpressure);
            if (!concurrencyReserved) {
                state->AddDiagnostic(
                    AsyncTaskDiagnosticKind::Backpressure, group.get(), nullptr,
                    backpressure.IsValid() ? &backpressure : nullptr);
                return Result<AsyncTaskHandle>::Failure(concurrencyReserved.GetError());
            }
            concurrencyReservation =
                std::move(concurrencyReserved).Value();
        }
        bool reservedHere = false;
        if (!state->Retention.IsValid()) {
            const auto retained = state->EnsureRetentionReservation();
            if (retained != RetainedArenaRegistry::ReserveResult::Success) {
                state->AddDiagnostic(
                    AsyncTaskDiagnosticKind::Backpressure, group.get());
                const auto code =
                    retained ==
                            RetainedArenaRegistry::ReserveResult::CapacityExhausted
                        ? "async.retained_arena_capacity_exhausted"
                        : retained == RetainedArenaRegistry::ReserveResult::LogicalCapacityExhausted
                            ? "async.retained_arena_logical_capacity_exhausted"
                            : "async.retained_arena_service_unavailable";
                return Result<AsyncTaskHandle>::Failure(
                    code,
                    "The Host could not reserve bounded retained WorkerArena service capacity.");
            }
            reservedHere = true;
        }
        const auto index =
            static_cast<std::uint32_t>(group->TaskRecords.size());
        taskHandle = AsyncTaskHandle{group->Handle, index,
            group->HostRetirementCallback ? group->CallbackGeneration : 1};
        // Pending includes running tasks; the new task can require at most one
        // additional lane. Never publish a batch of fallible enqueue operations.
        bool dispatcherReserved = false;
        bool recordPublished = false;
        bool providerClosed = false;
        try {
            // Same linearization lock as Resource Host Draining. Keep through
            // enqueue, Armed and counters, but release before rollback/pin drop.
            HostAdmissionGuard admission(group->NativeClaim ? group->NativeClaim->AdmissionRoutes() :
                std::span<const HostAdmissionRoute>{});
            if (!admission.Active()) { providerClosed = true; throw std::bad_alloc{}; }
            if (FailNextTaskRecordPublishFlag.exchange(
                    false, std::memory_order_acq_rel)) {
                throw std::bad_alloc{};
            }
            group->TaskRecords.push_back(SharedState::TaskRecord{
                AsyncTaskSnapshot{
                    taskHandle,
                    AsyncTaskState::Queued,
                    0,
                    0,
                    owned ? request.Payload.BudgetBytes : request.BudgetBytes,
                    std::move(request.Access),
                },
                std::move(request.Instance),
                request.Invoke,
                owned ? AsyncHostTaskBaseChargeBytes : chargedBudgetBytes,
                std::move(workReservation),
                std::move(concurrencyReservation),
                std::move(payload),
                AsyncTaskOutcome::Succeeded,
                std::move(nativePrepared),
            });
            recordPublished = true;
            if (needsDispatcher) {
                ++group->Dispatchers;
                dispatcherReserved = true;
                if (FailNextTaskDispatcherPublishFlag.exchange(
                        false, std::memory_order_acq_rel)) {
                    throw std::bad_alloc{};
                }
                if (state->Observation) dispatcher->EnqueuedAt = CostNow();
                const auto observedShell = dispatcher->Slot;
                state->Arena.enqueue(std::move(*dispatcher));
                if (state->Observation) state->Physical->ObserveEnqueueReturn(observedShell, CostNow());
            }
            auto& published = group->TaskRecords.back();
            if (state->Observation) published.CostPublished = CostNow();
            if (published.Payload) published.Payload->Armed = true;
            if (parentTask && owned) ++parentTask->View.PendingChildren;
            published.View.StateRevision = state->Touch();
            published.View.LastStateChange = state->Clock;
            if (group->HostRetirementCallback) {
                AdvanceIdentity(group->CallbackGeneration);
            }
            ++group->PendingTasks;
            ++state->QueuedTasks;
            if (!group->HostRetirementCallback) ++state->OrdinaryQueuedTasks;
            state->BudgetBytes += chargedBudgetBytes;
        } catch (...) {
            if (dispatcherReserved) --group->Dispatchers;
            if (recordPublished && !group->TaskRecords.empty() &&
                group->TaskRecords.back().View.Handle == taskHandle) {
                rejectedInstance = std::move(group->TaskRecords.back().Instance);
                group->TaskRecords.pop_back();
            }
            if (reservedHere) {
                const auto reservation = state->TakeRetentionReservation();
                if (reservation.IsValid()) BlockedArenas().Release(reservation);
            }
            return Result<AsyncTaskHandle>::Failure(
                providerClosed ? "access.invocation_closed" : "async.task_allocation_failed",
                providerClosed ? "Resource Host closed before Task publication." : "The Host could not retain CPU Task state.");
        }
    }
    return Result<AsyncTaskHandle>::Success(taskHandle);
}

Result<void> AsyncTaskGroupRuntime::Cancel(
    AsyncTaskGroupHandle handle,
    AsyncCancelReason reason) noexcept {
    auto state = _state;
    {
        auto lock = LockTaskGroupMutex(state->Mutex);
        auto* root = state->Find(handle);
        if (root == nullptr) {
            return Result<void>::Failure(
                "async.task_group_handle_stale",
                "The TaskGroup handle does not identify a live Host record.");
        }
        if (root->State == AsyncTaskGroupState::Cancelled ||
            root->State == AsyncTaskGroupState::Cancelling) {
            return Result<void>::Failure(
                "async.task_group_cancel_duplicate",
                "TaskGroup cancellation already owns the terminal transition.");
        }
        if (root->State == AsyncTaskGroupState::Completed ||
            root->State == AsyncTaskGroupState::Failed) {
            return Result<void>::Failure(
                "async.task_group_cancel_settled",
                "TaskGroup completion already owns the terminal transition.");
        }
        for (auto& slot : state->Groups) {
            if (slot.Record == nullptr ||
                !state->IsAncestor(handle, slot.Record->Handle)) {
                continue;
            }
            state->MarkCancelling(*slot.Record, reason);
        }
    }
    // The fixed slot table keeps cancellation allocation-free. Copy one
    // shared owner at a time so oneTBB is never called while Mutex is held.
    for (std::size_t index = 0; index < state->Groups.size(); ++index) {
        std::shared_ptr<SharedState::GroupRecord> group;
        {
            auto lock = LockTaskGroupMutex(state->Mutex);
            const auto& slot = state->Groups[index];
            if (slot.Record != nullptr &&
                state->IsAncestor(handle, slot.Record->Handle) &&
                slot.Record->Lifecycle.IsCancellationRequested()) {
                group = slot.Record;
            }
        }
        if (group != nullptr) group->Tasks.cancel();
    }
    state->SettleNativeGroups();
    return Result<void>::Success();
}

Result<void> AsyncTaskGroupRuntime::Join(
    AsyncTaskGroupHandle handle,
    std::uint64_t maxWaitNanoseconds) {
    if (ActiveTaskContext && CurrentTaskOwnsGroup(*ActiveTaskContext, handle))
        return JoinFromTask(*ActiveTaskContext, handle, maxWaitNanoseconds);
    return JoinImpl(handle, maxWaitNanoseconds, 0, ExecutionAffinity::SchedulerThread);
}

Result<void> AsyncTaskGroupRuntime::JoinFromCommand(AsyncTaskGroupHandle handle,
    std::uint64_t wait, std::uint64_t invocation, ExecutionAffinity affinity, EffectiveInvocationPlacement placement) {
    if (!invocation) return Result<void>::Failure("async.task_group_command_mismatch", "A current Command identity is required.");
    return JoinImpl(handle, wait, invocation, affinity, placement, true);
}

Result<void> AsyncTaskGroupRuntime::JoinFromTask(const AsyncTaskContext& context,
    AsyncTaskGroupHandle handle, std::uint64_t wait) {
    if (!CurrentTaskOwnsGroup(context, handle))
        return Result<void>::Failure("async.task_group_foreign", "Only the actual creating Task may Join this group.");
    return JoinImpl(handle, wait, 0, ExecutionAffinity::SchedulerThread,
        EffectiveInvocationPlacement::LegacyAffinity, true);
}

std::size_t AsyncTaskGroupRuntime::GroupCapacity() const noexcept {
    return _state->Config.MaxGroups;
}

bool AsyncTaskGroupRuntime::HasCompletedJoin(AsyncTaskGroupHandle handle) const noexcept {
    auto lock = LockTaskGroupMutex(_state->Mutex);
    const auto* group = _state->Find(handle);
    return group && group->ExplicitlyJoined;
}

Result<void> AsyncTaskGroupRuntime::JoinImpl(AsyncTaskGroupHandle handle,
    std::uint64_t maxWaitNanoseconds, std::uint64_t commandInvocation, ExecutionAffinity affinity,
    EffectiveInvocationPlacement placement, bool explicitJoin) {
    auto state = _state;
    const auto waitNanoseconds = maxWaitNanoseconds == 0 ? state->Config.MaxJoinNanoseconds :
        std::min(maxWaitNanoseconds, state->Config.MaxJoinNanoseconds);
    const auto deadline = JoinDeadline(waitNanoseconds);
    std::shared_ptr<SharedState::GroupRecord> group;
    struct JoinAttempt final {
        SharedState& State;
        std::shared_ptr<SharedState::GroupRecord> Group;
        ~JoinAttempt() {
            if (!Group) return;
            auto lock = LockTaskGroupMutex(State.Mutex);
            if (State.Find(Group->Handle) == Group.get()) Group->JoinInProgress = false;
        }
    } attempt{*state, {}};
    {
        auto lock = LockTaskGroupMutex(state->Mutex);
        auto* found = state->Find(handle);
        if (found == nullptr) {
            return Result<void>::Failure(
                "async.task_group_handle_stale",
                "The TaskGroup handle does not identify a live Host record.");
        }
        if (commandInvocation && found->StructuredPayloads && (found->Submitter.CommandInvocation != commandInvocation ||
                found->ParentTask.IsValid() || found->ParentAffinity != affinity || found->ParentPlacement != placement))
            return Result<void>::Failure("async.task_group_command_mismatch", "Only the original submitting Command can help this group.");
        if (ActiveTaskGroup.Provider == state->Provider &&
            state->IsAncestor(handle, ActiveTaskGroup)) {
            state->AddDiagnostic(
                AsyncTaskDiagnosticKind::JoinCycle, found);
            return Result<void>::Failure(
                "async.task_group_join_cycle",
                "A Task cannot Join itself or one of its ancestor groups.");
        }
        if (explicitJoin && found->ExplicitlyJoined) {
            return Result<void>::Failure("async.task_group_already_joined",
                "The creating invocation has already completed this group's Join.");
        }
        if (found->JoinInProgress) {
            return Result<void>::Failure(
                "async.task_group_join_in_progress",
                "Only one structured Join may own a TaskGroup at a time.");
        }
        if ((found->State == AsyncTaskGroupState::Completed || found->State == AsyncTaskGroupState::Cancelled ||
             found->State == AsyncTaskGroupState::Failed) && SharedState::UsesSettled(*found)) {
            return SharedState::JoinedResult(*found, explicitJoin);
        }
        group = state->Groups[handle.Index].Record;
        attempt.Group = group;
        group->JoinInProgress = true;
        if (group->State == AsyncTaskGroupState::Open) {
            group->State = AsyncTaskGroupState::Joining;
            group->StateRevision = state->Touch();
            group->LastStateChange = state->Clock;
        }
    }

    state->SettleNativeGroups();

    struct SuspendedInvocation {
        SharedState* State;
        AsyncTaskHandle Task;
        SuspendedInvocation(SharedState* state, AsyncTaskHandle task) : State(state), Task(task) {
            if (!Task.IsValid()) return;
            auto lock = LockTaskGroupMutex(State->Mutex);
            if (auto* record = State->FindTask(Task)) record->View.Suspended = true;
        }
        ~SuspendedInvocation() {
            if (!Task.IsValid()) return;
            auto lock = LockTaskGroupMutex(State->Mutex);
            if (auto* record = State->FindTask(Task)) record->View.Suspended = false;
        }
    } suspended(state.get(), ActiveTask);
    if (placement != EffectiveInvocationPlacement::Named && (ActiveTaskGroup.IsValid() ||
        (commandInvocation && group->StructuredPayloads && affinity == ExecutionAffinity::AnyWorker))) {
        const auto failForBudget = [&]() -> Result<void> {
            {
                auto lock = LockTaskGroupMutex(state->Mutex);
                if (state->Find(handle) == group.get()) {
                    group->Lifecycle.RequestCancellation();
                    group->CancelReason = AsyncCancelReason::Deadline;
                    group->State = AsyncTaskGroupState::Cancelling;
                    group->StateRevision = state->Touch();
                    group->LastStateChange = state->Clock;
                    state->CancelQueuedTasks(*group);
                    state->AddDiagnostic(
                        AsyncTaskDiagnosticKind::JoinBudgetExceeded,
                        group.get());
                }
            }
            group->Tasks.cancel();
            state->SettleNativeGroups();
            return Result<void>::Failure(
                "async.task_group_join_budget_exceeded",
                "Cooperative TaskGroup Join reached its bounded duration budget.");
        };

        for (;;) {
            std::uint64_t observed;
            {
                auto lock = LockTaskGroupMutex(state->Mutex);
                if (state->Find(handle) != group.get())
                    return Result<void>::Failure("async.task_group_handle_stale", "The group retired while joining.");
                if (SharedState::UsesSettled(*group)) break;
                observed = state->Revision;
            }
            if (std::chrono::steady_clock::now() >= deadline) {
                return failForBudget();
            }
            if (state->HelpOneQueuedTask(group, deadline)) continue;

            auto lock = LockTaskGroupMutex(state->Mutex);
            if (state->Find(handle) != group.get()) {
                return Result<void>::Failure(
                    "async.task_group_handle_stale",
                    "The TaskGroup was released while Join was active.");
            }
            if (SharedState::UsesSettled(*group)) break;
            if (!WaitTaskGroupUntil(state->Condition, lock, deadline, [&] {
                return state->Find(handle) != group.get() ||
                           SharedState::UsesSettled(*group) || state->Revision != observed;
                })) {
                lock.unlock();
                return failForBudget();
            }
            if (state->Find(handle) != group.get()) {
                return Result<void>::Failure(
                    "async.task_group_handle_stale",
                    "The TaskGroup was released while Join was active.");
            }
            if (!SharedState::UsesSettled(*group)) continue;
            break;
        }
    } else {
        CostSpan wait(state->Observation.get(), Cost::JoinWaitNs);
        CostAdd(state->Observation.get(), Cost::JoinCalls);
        auto lock = LockTaskGroupMutex(state->Mutex);
        if (!WaitTaskGroupUntil(state->Condition, lock, deadline, [&] {
                return state->Find(handle) != group.get() ||
                       SharedState::UsesSettled(*group);
            })) {
            group->Lifecycle.RequestCancellation();
            group->CancelReason = AsyncCancelReason::Deadline;
            group->State = AsyncTaskGroupState::Cancelling;
            group->StateRevision = state->Touch();
            group->LastStateChange = state->Clock;
            state->CancelQueuedTasks(*group);
            state->AddDiagnostic(
                AsyncTaskDiagnosticKind::JoinBudgetExceeded, group.get());
            lock.unlock();
            group->Tasks.cancel();
            state->SettleNativeGroups();
            return Result<void>::Failure(
                "async.task_group_join_budget_exceeded",
                "TaskGroup Join reached its bounded duration budget.");
        }
    }

    auto lock = LockTaskGroupMutex(state->Mutex);
    if (state->Observation && group->CostReady)
        CostAdd(state->Observation.get(), Cost::ReadyToJoinNs, CostNow() - group->CostReady);
    if (state->Find(handle) != group.get()) {
        return Result<void>::Failure(
            "async.task_group_handle_stale",
            "The TaskGroup was released while Join was active.");
    }
    if (group->Lifecycle.IsCancellationRequested() || group->HasCancelledTask) {
        state->FinalizeCancelledTasks(*group);
        group->State = AsyncTaskGroupState::Cancelled;
        static_cast<void>(group->Lifecycle.TryFinish(WorkOutcome::Cancelled));
    } else if (group->Failed) {
        group->State = AsyncTaskGroupState::Failed;
        static_cast<void>(group->Lifecycle.TryFinish(WorkOutcome::Failed));
    } else {
        group->State = AsyncTaskGroupState::Completed;
        static_cast<void>(group->Lifecycle.TryFinish(WorkOutcome::Succeeded));
    }
    group->StateRevision = state->Touch();
    group->LastStateChange = state->Clock;
    return SharedState::JoinedResult(*group, explicitJoin);
}

bool AsyncTaskGroupRuntime::HasNativeDelegation(const std::shared_ptr<HostNativeClaimOwner>& claim,
    AsyncTaskSubmitter submitter, const HostNativeGrantUse& use) const {
    auto lock = LockTaskGroupMutex(_state->Mutex);
    return _state->NativeDelegated(claim, submitter, use);
}

bool AsyncTaskGroupRuntime::HasActiveTaskInvocation() noexcept { return ActiveTaskContext != nullptr; }
bool AsyncTaskGroupRuntime::IsCurrentTaskInvocation(const AsyncTaskContext& context) noexcept {
    // Bind authority to the exact invocation frame, including zero-identity
    // frames and helper epilogues which have already restored parent TLS.
    return ActiveTaskContext == &context && context.Self == ActiveTask &&
        ActiveTaskExecution && ActiveTaskExecution->IsActualFrame();
}

bool AsyncTaskGroupRuntime::CurrentTaskOwnsGroup(const AsyncTaskContext& context, AsyncTaskGroupHandle handle) const {
    if (!IsCurrentTaskInvocation(context)) return false;
    auto lock = LockTaskGroupMutex(_state->Mutex);
    const auto* task = _state->FindTask(context.Self);
    const auto* parent = _state->Find(context.Self.Group);
    const auto* group = _state->Find(handle);
    return task && parent && group && task->View.State == AsyncTaskState::Running &&
        !task->View.CallbackReturned && group->ParentTask == context.Self &&
        group->Owner == parent->Owner && group->World == parent->World &&
        group->ExecutionSet == parent->ExecutionSet && group->PlanGeneration == parent->PlanGeneration &&
        group->Partition == parent->Partition && group->OriginEpoch == parent->OriginEpoch;
}

Result<HostNativeBatchView> AsyncTaskGroupRuntime::BorrowNative(const AsyncTaskContext& context,
    const std::shared_ptr<const void>& grant, std::uint64_t offset, std::uint64_t bytes, CommandAccessMode mode) {
    return BorrowAccess(context, grant, offset, bytes, mode, nullptr);
}

Result<HostResolvedGrant> AsyncTaskGroupRuntime::ResolveGrant(const AsyncTaskContext& context, TyeAbiOpaqueHandle handle) const {
    using Output = Result<HostResolvedGrant>;
    if (!IsCurrentTaskInvocation(context)) return Output::Failure("access.task_context_unbound", "The actual current Task is required.");
    auto lock = LockTaskGroupMutex(_state->Mutex);
    const auto* group = _state->Find(context.Self.Group);
    const auto* task = _state->FindTask(context.Self);
    if (!group || !group->NativeClaim || !task || !task->Native ||
        task->View.State != AsyncTaskState::Running || task->View.CallbackReturned)
        return Output::Failure("access.grant_not_admitted", "The Task has no admitted shared access.");
    auto resolved = group->NativeClaim->ResolveGrant(handle);
    if (!resolved) return resolved;
    for (const auto& use : task->Native->Grants) {
        if (use.Grant != resolved.Value().Use.Grant) continue;
        resolved.Value().Use.Mode = use.Mode;
        resolved.Value().Mode = use.Mode == CommandAccessMode::Read ? TYE_ABI_ACCESS_READ : TYE_ABI_ACCESS_WRITE;
        return resolved;
    }
    return Output::Failure("access.grant_not_admitted", "This Task did not receive the grant at Submit.");
}

std::uint64_t AsyncTaskGroupRuntime::CurrentTaskFeatures(const AsyncTaskContext& context) const {
    if (!IsCurrentTaskInvocation(context)) return 0;
    auto lock = LockTaskGroupMutex(_state->Mutex);
    const auto* group = _state->Find(context.Self.Group);
    const auto* task = _state->FindTask(context.Self);
    return group && task && !task->View.CallbackReturned && task->View.State == AsyncTaskState::Running ?
        group->Grant.GrantedFeatures : 0;
}
std::shared_ptr<const HostContractSelection> AsyncTaskGroupRuntime::CurrentTaskSelection(const AsyncTaskContext& context) const {
    if (!IsCurrentTaskInvocation(context)) return {};
    auto lock = LockTaskGroupMutex(_state->Mutex);
    const auto* group = _state->Find(context.Self.Group);
    const auto* task = _state->FindTask(context.Self);
    return group && task && !task->View.CallbackReturned && task->View.State == AsyncTaskState::Running ? group->Grant.Selection : nullptr;
}

Result<TyeAbiResourceViewV1> AsyncTaskGroupRuntime::BorrowView(const AsyncTaskContext& context,
    const std::shared_ptr<const void>& grant) {
    TyeAbiResourceViewV1 view{};
    auto borrowed = BorrowAccess(context, grant, 0, 0, CommandAccessMode::Read, &view);
    if (!borrowed) return Result<TyeAbiResourceViewV1>::Failure(borrowed.GetError());
    return Result<TyeAbiResourceViewV1>::Success(view);
}

Result<HostNativeBatchView> AsyncTaskGroupRuntime::BorrowAccess(const AsyncTaskContext& context,
    const std::shared_ptr<const void>& grant, std::uint64_t offset, std::uint64_t bytes, CommandAccessMode mode,
    TyeAbiResourceViewV1* stableView) {
    using Output = Result<HostNativeBatchView>;
    if (!IsCurrentTaskInvocation(context))
        return Output::Failure("access.task_context_unbound", "Borrow requires the actual current Task invocation.");
    auto state = _state;
    std::shared_ptr<SharedState::GroupRecord> group;
    {
        auto lock = LockTaskGroupMutex(state->Mutex);
        if (state->Find(context.Self.Group)) group = state->Groups[context.Self.Group.Index].Record;
    }
    if (!group || !group->NativeClaim)
        return Output::Failure("access.grant_not_admitted", "This Task has no native access authority.");
    std::optional<PublicationVisibilityGuard> gate;
    gate.emplace(group->NativeClaim->Gate());
    auto lock = LockTaskGroupMutex(state->Mutex);
    auto* task = state->FindTask(context.Self);
    if (!task || !task->Native || task->View.State != AsyncTaskState::Running || task->View.CallbackReturned)
        return Output::Failure("access.task_context_unbound", "The Task callback authority is closed.");
    auto& native = *task->Native;
    const HostNativeGrantUse use{grant, mode};
    auto found = std::find_if(native.Grants.begin(), native.Grants.end(), [&](const auto& own) {
        return own.Grant == grant && ModeWithin(mode, own.Mode);
    });
    if (found == native.Grants.end()) return Output::Failure("access.mode_denied", "The Task did not capture this grant and mode at Submit.");
    if (state->NativeDelegated(group->NativeClaim, {0, context.Self}, use))
        return Output::Failure("access.range_delegated", "The Task's child group still owns this range.");
    for (const auto& borrow : native.Borrows) {
        if (!borrow.Sequence) continue;
        auto other = native.Grants[borrow.Grant]; other.Mode = borrow.Mode;
        if (group->NativeClaim->Overlaps(use, other) && (mode == CommandAccessMode::Write || other.Mode == CommandAccessMode::Write))
            return Output::Failure("access.borrow_busy", "Release the existing conflicting Task batch first.");
    }
    auto free = std::find_if(native.Borrows.begin(), native.Borrows.end(), [](const auto& b) { return !b.Sequence; });
    if (free == native.Borrows.end() || !native.NextBorrow)
        return Output::Failure("access.borrow_capacity", "The bounded Task borrow ledger is full.");
    const auto sequence = TakeIdentity(native.NextBorrow);
    *free = {static_cast<std::size_t>(found - native.Grants.begin()), sequence, mode, {}, stableView != nullptr};
    const auto identity = SharedState::BorrowIdentity(*group, *task);
    HostAccessGuardToken original;
    lock.unlock(); gate.reset();
    auto view = [&]() -> Output {
        if (!stableView) return group->NativeClaim->BorrowTaskGuard(use, group->GuardUses, identity, offset, bytes, original);
        auto result = group->NativeClaim->BorrowTaskView(use, group->GuardUses, identity);
        if (!result) return Output::Failure(result.GetError());
        *stableView = result.Value(); original = {stableView->Token.Id, stableView->Token.Provider};
        return Output::Success({});
    }();
    gate.emplace(group->NativeClaim->Gate()); RelockTaskGroupMutex(lock);
    // Cancellation preserves a running invocation's cleanup authority. The
    // stable TaskRecord cannot be retired while this actual TLS callback runs.
    if (state->FindTask(context.Self) != task || task->View.CallbackReturned ||
        task->View.State != AsyncTaskState::Running || task->Native->Identity != identity.Invocation) {
        lock.unlock(); gate.reset();
        if (original.Id) static_cast<void>(group->NativeClaim->ReleaseTaskGuard(use, group->GuardUses, identity, original));
        return Output::Failure("access.task_context_unbound", "Task authority changed during borrow preparation.");
    }
    if (!view) { *free = {}; return view; }
    free->Guard = original;
    free->Offset = offset; free->Bytes = bytes;
    if (!stableView) view.Value().Token = {native.Identity, sequence};
    return view;
}

Result<void> AsyncTaskGroupRuntime::ReleaseNative(const AsyncTaskContext& context, HostNativeBorrowToken token) {
    return ReleaseAccess(context, token, {}, false);
}

Result<void> AsyncTaskGroupRuntime::ReleaseView(const AsyncTaskContext& context, TyeAbiResourceViewTokenV1 token) {
    return ReleaseAccess(context, {}, {token.Id, token.Provider}, true);
}

Result<TyeAbiResourceViewV1> AsyncTaskGroupRuntime::QueryView(const AsyncTaskContext& context, TyeAbiResourceViewTokenV1 token) {
    using Output = Result<TyeAbiResourceViewV1>;
    if (!IsCurrentTaskInvocation(context))
        return Output::Failure("access.task_context_unbound", "Query requires the actual current Task invocation.");
    auto lock = LockTaskGroupMutex(_state->Mutex);
    auto* task = _state->FindTask(context.Self);
    if (!task || !task->Native || task->View.State != AsyncTaskState::Running || task->View.CallbackReturned || !token.Id)
        return Output::Failure("access.borrow_stale", "The Task View authority is closed.");
    auto found = std::find_if(task->Native->Borrows.begin(), task->Native->Borrows.end(), [&](const auto& b) {
        return b.Sequence && b.View && !b.Releasing && b.Guard.Id == token.Id && b.Guard.Provider == token.Provider;
    });
    if (found == task->Native->Borrows.end()) return Output::Failure("access.borrow_stale", "View token is not owned by this Task.");
    auto group = _state->Groups[context.Self.Group.Index].Record;
    auto use = task->Native->Grants[found->Grant]; use.Mode = found->Mode;
    const auto identity = SharedState::BorrowIdentity(*group, *task);
    lock.unlock();
    return group->NativeClaim->QueryTaskView(use, group->GuardUses, identity, {token.Id, token.Provider});
}

bool AsyncTaskGroupRuntime::HasTaskAccess(const AsyncTaskContext& context, bool resourceNativeOnly) const {
    if (!IsCurrentTaskInvocation(context)) return false;
    auto lock = LockTaskGroupMutex(_state->Mutex);
    const auto* task = _state->FindTask(context.Self);
    const auto* group = _state->Find(context.Self.Group);
    if (!task || !task->Native || !group || !group->NativeClaim || task->View.CallbackReturned ||
        task->View.State != AsyncTaskState::Running) return false;
    return std::any_of(task->Native->Grants.begin(), task->Native->Grants.end(), [&](const auto& use) {
        return !resourceNativeOnly || group->NativeClaim->IsResourceNative(use);
    });
}

Result<TyeResourceBorrowViewV1> AsyncTaskGroupRuntime::QueryResource(const AsyncTaskContext& context, HostNativeBorrowToken token) {
    using Output = Result<TyeResourceBorrowViewV1>;
    if (!IsCurrentTaskInvocation(context)) return Output::Failure("access.task_context_unbound", "Query requires the actual Task callback.");
    auto lock = LockTaskGroupMutex(_state->Mutex);
    auto* task = _state->FindTask(context.Self);
    if (!task || !task->Native || task->View.State != AsyncTaskState::Running || task->View.CallbackReturned ||
        token.Invocation != task->Native->Identity || !token.Sequence)
        return Output::Failure("access.borrow_stale", "The Resource borrow belongs to another or finished Task.");
    auto found = std::find_if(task->Native->Borrows.begin(), task->Native->Borrows.end(), [&](const auto& b) {
        return b.Sequence == token.Sequence && !b.View && !b.Releasing && b.Guard.Id;
    });
    if (found == task->Native->Borrows.end()) return Output::Failure("access.borrow_stale", "Resource borrow is no longer active.");
    auto group = _state->Groups[context.Self.Group.Index].Record;
    auto use = task->Native->Grants[found->Grant]; use.Mode = found->Mode;
    const auto identity = SharedState::BorrowIdentity(*group, *task);
    const auto guard = found->Guard; const auto offset = found->Offset, bytes = found->Bytes;
    lock.unlock();
    return group->NativeClaim->QueryTaskResource(use, group->GuardUses, identity, guard, offset, bytes);
}

Result<void> AsyncTaskGroupRuntime::ReleaseAccess(const AsyncTaskContext& context, HostNativeBorrowToken token,
    HostAccessGuardToken viewToken, bool view) {
    if (!IsCurrentTaskInvocation(context))
        return Result<void>::Failure("access.task_context_unbound", "Release requires the actual current Task invocation.");
    auto lock = LockTaskGroupMutex(_state->Mutex);
    auto* task = _state->FindTask(context.Self);
    if (!task || !task->Native || task->View.State != AsyncTaskState::Running || task->View.CallbackReturned ||
        (view ? !viewToken.Id : (token.Invocation != task->Native->Identity || !token.Sequence)))
        return Result<void>::Failure("access.borrow_stale", "The native batch belongs to another or finished Task.");
    auto found = std::find_if(task->Native->Borrows.begin(), task->Native->Borrows.end(),
        [&](const auto& b) { return b.Sequence && !b.Releasing && b.View == view && (view ?
            b.Guard.Id == viewToken.Id && b.Guard.Provider == viewToken.Provider : b.Sequence == token.Sequence); });
    if (found == task->Native->Borrows.end()) return Result<void>::Failure("access.borrow_stale", "The Task batch was already released.");
    auto group = _state->Groups[context.Self.Group.Index].Record;
    const auto identity = SharedState::BorrowIdentity(*group, *task);
    auto use = task->Native->Grants[found->Grant]; use.Mode = found->Mode;
    const auto original = found->Guard;
    found->Releasing = true; // Keep the conflict slot occupied until the original guard returns.
    lock.unlock();
    auto released = group->NativeClaim->ReleaseTaskGuard(use, group->GuardUses, identity, original);
    RelockTaskGroupMutex(lock);
    if (!released) { found->Releasing = false; return released; }
    *found = {};
    return Result<void>::Success();
}

Result<AsyncTaskPayloadReclaim> AsyncTaskGroupRuntime::ReclaimPayload(
    AsyncTaskHandle handle, AsyncTaskSubmitter submitter) noexcept {
    auto state = _state;
    auto lock = LockTaskGroupMutex(state->Mutex);
    auto* group = state->Find(handle.Group);
    auto* task = state->FindTask(handle);
    if (!group || group->ReleasingPayloads || !task || !task->Payload || group->Submitter != submitter ||
        (submitter.Task.IsValid() && (!ActiveTaskContext ||
            !IsCurrentTaskInvocation(*ActiveTaskContext) || ActiveTask != submitter.Task))) {
        return Result<AsyncTaskPayloadReclaim>::Failure("async.task_reclaim_unauthorized",
            "Only the original Host-authenticated submitting invocation may reclaim this payload.");
    }
    if (!task->View.UseExited) {
        return Result<AsyncTaskPayloadReclaim>::Failure("async.task_use_not_exited",
            "Payload reclamation waits for the Task and its descendants to exit.");
    }
    if (!task->Payload->Armed || task->View.PayloadReclaimed) {
        return Result<AsyncTaskPayloadReclaim>::Failure("async.task_payload_already_reclaimed",
            "Payload ownership has already left this record.");
    }
    AsyncTaskPayloadReclaim reclaimed{task->Outcome, task->Payload->Payload};
    task->Payload->Armed = false;
    task->View.PayloadReclaimed = true;
    task->Payload->Payload = {};
    task->Payload->PayloadReservation.Reset();
    state->BudgetBytes -= std::min(state->BudgetBytes, reclaimed.Payload.BudgetBytes);
    task->View.StateRevision = state->Touch();
    task->View.LastStateChange = state->Clock;
    return Result<AsyncTaskPayloadReclaim>::Success(reclaimed);
}

Result<bool> AsyncTaskGroupRuntime::ReleaseRetirementCallbacks(AsyncTaskGroupHandle handle) noexcept {
    // A non-waiting Host settlement operation. It never enters structured Join,
    // which may help queued tasks or cancel them on deadline from a worker.
    {
        auto lock = LockTaskGroupMutex(_state->Mutex);
        auto* group = _state->Find(handle);
        if (group == nullptr || !group->HostRetirementCallback) {
            return Result<bool>::Failure("async.source_callback_group_invalid",
                "The source callback no longer identifies its original Host group.");
        }
        if (!SharedState::UsesSettled(*group) ||
            group->Lifecycle.ActiveExecutors() != 0) {
            return Result<bool>::Success(false);
        }
        // This operation publishes the logical outcome below. Requiring
        // IsExecutionSettled here would wait for its own unfinished outcome.
        static_cast<void>(group->Lifecycle.TryFinish(WorkOutcome::Succeeded));
        group->State = AsyncTaskGroupState::Completed;
        group->StateRevision = _state->Touch();
        group->LastStateChange = _state->Clock;
    }
    auto released = ReleaseTaskGroup(handle);
    if (!released) return Result<bool>::Failure(released.GetError());
    return Result<bool>::Success(true);
}

Result<void> AsyncTaskGroupRuntime::ReleaseTaskGroup(
    AsyncTaskGroupHandle handle) noexcept {
    return ReleaseTaskGroupImpl(handle, nullptr);
}

Result<void> AsyncTaskGroupRuntime::ReleaseTaskGroupImpl(
    AsyncTaskGroupHandle handle, ReleaseDisposition* disposition) noexcept {
    if (disposition) *disposition = ReleaseDisposition::NotTransferred;
    std::shared_ptr<SharedState::GroupRecord> retiredGroup;
    auto state = _state;
    state->SettleNativeGroups();
    {
        auto lock = LockTaskGroupMutex(state->Mutex);
        auto* group = state->Find(handle);
        if (group && group->ReleasingPayloads && !group->PayloadsDropped) {
            if (group->PayloadDropWaiting) {
                auto cleanup = state->SchedulePayloadCleanupLocked(state->Groups[handle.Index].Record);
                if (!cleanup)
                    state->AddDiagnostic(AsyncTaskDiagnosticKind::RetirementBlocked, group);
            }
            if (disposition && group->StructuredPayloads && SharedState::UsesSettled(*group) &&
                group->Lifecycle.IsExecutionSettled()) {
                group->FinishOwnsCleanup = true;
                *disposition = ReleaseDisposition::DeferredPayload;
            }
            return Result<void>::Failure("async.task_payload_retirement_pending",
                "Payload Drop still owns this group and its retirement identity.");
        }
        if (group && group->StructuredPayloads) {
            const bool terminal = group->State == AsyncTaskGroupState::Completed ||
                group->State == AsyncTaskGroupState::Cancelled || group->State == AsyncTaskGroupState::Failed;
            if (!terminal || !SharedState::UsesSettled(*group) || !group->Lifecycle.IsExecutionSettled())
                return Result<void>::Failure("async.task_group_not_terminal", "Task use has not exited.");
            if (std::any_of(state->Groups.begin(), state->Groups.end(), [&](const auto& slot) {
                    return slot.Record && slot.Record->ParentGroup == handle;
                })) return Result<void>::Failure("async.task_group_child_live", "Child groups must retire first.");
            auto cleanup = state->SchedulePayloadCleanupLocked(state->Groups[handle.Index].Record);
            if (!cleanup || cleanup.Value() == SharedState::PayloadCleanupState::Pending) {
                // This exact record accepted final ownership while holding the
                // same lock. A later pump cannot invalidate the handoff proof.
                if (disposition && group->ReleasingPayloads) {
                    group->FinishOwnsCleanup = true;
                    *disposition = ReleaseDisposition::DeferredPayload;
                }
                if (!cleanup) return Result<void>::Failure(cleanup.GetError());
                return Result<void>::Failure("async.task_payload_retirement_pending",
                    "Payload cleanup has been accepted and remains an enumerable retirement owner.");
            }
        }
        if (group == nullptr) {
            return Result<void>::Failure(
                "async.task_group_handle_stale",
                "The TaskGroup handle does not identify a live Host record.");
        }
        const bool terminal = group->State == AsyncTaskGroupState::Completed ||
                              group->State == AsyncTaskGroupState::Cancelled ||
                              group->State == AsyncTaskGroupState::Failed;
        if (!terminal || !SharedState::UsesSettled(*group) ||
            !group->Lifecycle.IsExecutionSettled()) {
            return Result<void>::Failure(
                "async.task_group_not_terminal",
                "Only a terminal TaskGroup can be released.");
        }
        if (std::any_of(
                state->Groups.begin(), state->Groups.end(),
                [&](const auto& slot) {
                    return slot.Record != nullptr &&
                           slot.Record->ParentGroup == handle;
                })) {
            return Result<void>::Failure(
                "async.task_group_child_live",
                "A TaskGroup cannot be released before its nested groups.");
        }
        auto& slot = state->Groups[handle.Index];
        state->BudgetBytes -=
            std::min(state->BudgetBytes, slot.Record->ChargedBudgetBytes);
        // Release is the TaskGroup admission linearization point. oneTBB may
        // still retain the terminal GroupRecord briefly through its waiter
        // closure, so record destruction cannot own grant capacity release.
        slot.Record->WorkBudgetReservation.Reset();
        for (auto& task : slot.Record->TaskRecords) {
            if (!task.Payload) continue;
            state->BudgetBytes -= std::min(state->BudgetBytes, task.ChargedBudgetBytes);
            task.WorkBudgetReservation.Reset();
        }
        slot.Record->CleanupConcurrencyReservation.Reset();
        if (slot.Record->HostRetirementCallback) --state->ReservedCleanupSlots;
        // Dispatcher/waiter closures may still own this record and its plugin
        // task instances. Keep the code pin IN the record until those destructors
        // have run; moving it to this caller would release it too early.
        if (slot.Record->NativeClaim) state->NativeGroupCount.fetch_sub(1, std::memory_order_release);
        retiredGroup = std::move(slot.Record);
        SharedState::AdvanceGeneration(slot.Generation);
        static_cast<void>(state->Touch());
        if (state->CanReleaseRetention()) {
            // Reserve already takes the registry lock under Mutex. Refund the
            // same slot before another Begin can observe an absent reservation;
            // registry Release never executes owner callbacks or destructors.
            const auto reservation = state->TakeRetentionReservation();
            if (reservation.IsValid()) BlockedArenas().Release(reservation);
        }
        if (disposition) *disposition = ReleaseDisposition::Retired;
    }
    return Result<void>::Success();
}

Result<AsyncQuiesceToken> AsyncTaskGroupRuntime::PrepareQuiesce(
    ModuleGenerationOwner owner,
    AsyncWorldIdentity world,
    AsyncCancelReason reason) noexcept {
    auto state = _state;
    auto lock = LockTaskGroupMutex(state->Mutex);
    const auto found = std::find_if(
        state->Quiesced.begin(), state->Quiesced.end(),
        [&](const auto& item) {
            return item.Owner == owner && item.World == world;
        });
    if (found != state->Quiesced.end()) {
        return Result<AsyncQuiesceToken>::Failure(
            "async.task_group_quiesce_transaction_conflict",
            "A distinct quiesce transaction already owns this WorkerArena scope.");
    }
    if (state->Quiesced.size() == state->Config.MaxGroups) {
        state->AddDiagnostic(AsyncTaskDiagnosticKind::Backpressure);
        return Result<AsyncQuiesceToken>::Failure(
            "async.task_group_quiesce_capacity_exhausted",
            "The bounded WorkerArena quiesce registry is full.");
    }
    const auto token = state->AllocateQuiesceToken();
    if (!token.IsValid()) {
        return Result<AsyncQuiesceToken>::Failure(
            "async.quiesce_identity_exhausted", "Quiesce identities are exhausted.");
    }
    try {
        state->Quiesced.push_back(
            SharedState::QuiescedOwner{token, owner, world, reason,
                                       AsyncQuiescePhase::Prepared});
        static_cast<void>(state->Touch());
    } catch (...) {
        return Result<AsyncQuiesceToken>::Failure(
            "async.task_group_quiesce_prepare_failed",
            "The WorkerArena could not retain its quiesce transaction.");
    }
    return Result<AsyncQuiesceToken>::Success(token);
}

Result<void> AsyncTaskGroupRuntime::AbortQuiesce(
    AsyncQuiesceToken token) noexcept {
    auto state = _state;
    auto lock = LockTaskGroupMutex(state->Mutex);
    auto found = std::find_if(
        state->Quiesced.begin(), state->Quiesced.end(),
        [&](const auto& item) { return item.Token == token; });
    if (found == state->Quiesced.end() ||
        found->Phase != AsyncQuiescePhase::Prepared) {
        return Result<void>::Failure(
            "async.task_group_quiesce_token_stale",
            "The WorkerArena quiesce token is not abortable.");
    }
    state->Quiesced.erase(found);
    static_cast<void>(state->Touch());
    return Result<void>::Success();
}

Result<AsyncQuiesceReport> AsyncTaskGroupRuntime::CommitQuiesce(
    AsyncQuiesceToken token) noexcept {
    if (FailNextQuiesceCommitFlag.exchange(
            false, std::memory_order_acq_rel)) {
        return Result<AsyncQuiesceReport>::Failure(
            "async.test_task_group_quiesce_commit_blocked",
            "The WorkerArena quiesce Commit was blocked for deterministic testing.");
    }
    auto state = _state;
    ModuleGenerationOwner owner;
    AsyncWorldIdentity world;
    AsyncCancelReason reason = AsyncCancelReason::Quiesce;
    {
        auto lock = LockTaskGroupMutex(state->Mutex);
        auto* scope = state->FindQuiesce(token);
        if (scope == nullptr || scope->Phase != AsyncQuiescePhase::Prepared) {
            return Result<AsyncQuiesceReport>::Failure(
                "async.task_group_quiesce_token_stale",
                "The WorkerArena quiesce token is not committable.");
        }
        owner = scope->Owner;
        world = scope->World;
        reason = scope->Reason;
        scope->Phase = AsyncQuiescePhase::CommittedRetiring;
        for (auto& slot : state->Groups) {
            if (slot.Record == nullptr ||
                (owner.IsValid() && slot.Record->Owner != owner) ||
                (world.IsValid() && slot.Record->World != world)) {
                continue;
            }
            state->MarkCancelling(*slot.Record, reason);
        }
        static_cast<void>(state->Touch());
    }
    for (std::size_t index = 0; index < state->Groups.size(); ++index) {
        std::shared_ptr<SharedState::GroupRecord> group;
        {
            auto lock = LockTaskGroupMutex(state->Mutex);
            const auto& slot = state->Groups[index];
            if (slot.Record != nullptr &&
                (!owner.IsValid() || slot.Record->Owner == owner) &&
                (!world.IsValid() || slot.Record->World == world) &&
                slot.Record->Lifecycle.IsCancellationRequested()) {
                group = slot.Record;
            }
        }
        if (group != nullptr) group->Tasks.cancel();
    }
    state->SettleNativeGroups();
    AsyncQuiesceReport report;
    report.AdmissionClosed = true;
    {
        auto lock = LockTaskGroupMutex(state->Mutex);
        report.RemainingBlockers = static_cast<std::size_t>(std::count_if(
            state->Groups.begin(), state->Groups.end(), [&](const auto& slot) {
                return slot.Record != nullptr &&
                       (!owner.IsValid() || slot.Record->Owner == owner) &&
                       (!world.IsValid() || slot.Record->World == world);
            }));
        report.RemainingBlockers += state->PhysicalBlockers(owner, world);
        if (report.RemainingBlockers == 0) {
            auto found = std::find_if(
                state->Quiesced.begin(), state->Quiesced.end(),
                [&](const auto& item) { return item.Token == token; });
            if (found != state->Quiesced.end()) {
                found->Phase = AsyncQuiescePhase::Retired;
                state->Quiesced.erase(found);
            }
        }
        static_cast<void>(state->Touch());
    }
    return Result<AsyncQuiesceReport>::Success(report);
}

Result<AsyncQuiesceReport> AsyncTaskGroupRuntime::BeginQuiesce(
    ModuleGenerationOwner owner,
    AsyncWorldIdentity world,
    AsyncCancelReason reason) noexcept {
    auto prepared = PrepareQuiesce(owner, world, reason);
    if (!prepared) {
        return Result<AsyncQuiesceReport>::Failure(prepared.GetError());
    }
    return CommitQuiesce(prepared.Value());
}

AsyncRetirementPumpReport AsyncTaskGroupRuntime::PumpRetirement(
    ModuleGenerationOwner owner,
    AsyncWorldIdentity world,
    std::size_t maximum,
    std::uint64_t executionSet,
    std::uint64_t planGeneration,
    std::uint64_t partition) noexcept {
    AsyncRetirementPumpReport report;
    auto state = _state;
    {
        auto lock = LockTaskGroupMutex(state->Mutex);
        for (auto& slot : state->Groups) {
            if (slot.Record != nullptr && !slot.Record->HostRetirementCallback &&
                SharedState::MatchesRetirementScope(
                    *slot.Record, owner, world, executionSet, planGeneration,
                    partition)) {
                state->MarkCancelling(
                    *slot.Record, AsyncCancelReason::Quiesce);
            }
        }
    }

    state->SettleNativeGroups();
    // Cancel and join one fixed slot at a time. shared_ptr copies do not
    // allocate, and no external oneTBB operation executes under Mutex.
    for (std::size_t index = 0; index < state->Groups.size(); ++index) {
        std::shared_ptr<SharedState::GroupRecord> group;
        {
            auto lock = LockTaskGroupMutex(state->Mutex);
            const auto& slot = state->Groups[index];
            if (slot.Record != nullptr && !slot.Record->HostRetirementCallback &&
                SharedState::MatchesRetirementScope(
                    *slot.Record, owner, world, executionSet, planGeneration,
                    partition) &&
                SharedState::IsCancellable(slot.Record->State)) {
                group = slot.Record;
            }
        }
        if (group == nullptr) continue;
        group->Tasks.cancel();
        if (state->JoinForRetirement(group) ==
            SharedState::RetirementJoinResult::Blocked) {
            ++report.BorrowBlocked;
        }
    }

    // Nested groups must release child-first. Nesting depth is bounded by the
    // immutable WorkerArena configuration, so descending fixed-slot scans do
    // not need a sortable scratch container.
    for (std::uint32_t depth = state->Config.MaxNestingDepth;
         depth != 0 && report.WorkReaped != maximum; --depth) {
        for (std::size_t index = 0;
             index < state->Groups.size() && report.WorkReaped != maximum;
             ++index) {
            AsyncTaskGroupHandle group;
            {
                auto lock = LockTaskGroupMutex(state->Mutex);
                const auto& slot = state->Groups[index];
                if (slot.Record != nullptr && !slot.Record->HostRetirementCallback &&
                    slot.Record->NestingDepth == depth &&
                    SharedState::MatchesRetirementScope(
                        *slot.Record, owner, world, executionSet,
                        planGeneration, partition) &&
                    (slot.Record->State == AsyncTaskGroupState::Completed ||
                     slot.Record->State == AsyncTaskGroupState::Cancelled ||
                     slot.Record->State == AsyncTaskGroupState::Failed)) {
                    group = slot.Record->Handle;
                }
            }
            if (group.IsValid() && ReleaseTaskGroup(group)) {
                ++report.WorkReaped;
                report.MadeProgress = true;
            }
        }
    }
    {
        auto lock = LockTaskGroupMutex(state->Mutex);
        report.RemainingBlockers = static_cast<std::size_t>(std::count_if(
            state->Groups.begin(), state->Groups.end(), [&](const auto& slot) {
                return slot.Record != nullptr &&
                       (!owner.IsValid() || slot.Record->Owner == owner) &&
                       (!world.IsValid() || slot.Record->World == world) &&
                       (executionSet == 0 ||
                        slot.Record->ExecutionSet == executionSet) &&
                       (planGeneration == 0 ||
                        slot.Record->PlanGeneration == planGeneration) &&
                       (partition == 0 || slot.Record->Partition == partition);
            }));
        report.RemainingBlockers += state->PhysicalBlockers(owner, world, executionSet, planGeneration, partition);
        for (auto iterator = state->Quiesced.begin();
             iterator != state->Quiesced.end();) {
            const auto blockers = static_cast<std::size_t>(std::count_if(
                state->Groups.begin(),
                state->Groups.end(),
                [&](const auto& slot) {
                    return slot.Record != nullptr &&
                           (!iterator->Owner.IsValid() ||
                            slot.Record->Owner == iterator->Owner) &&
                           (!iterator->World.IsValid() ||
                            slot.Record->World == iterator->World);
                }));
            if ((iterator->Phase == AsyncQuiescePhase::CommittedRetiring ||
                 iterator->Phase == AsyncQuiescePhase::ResidentRetiring) &&
                blockers == 0 && state->PhysicalBlockers(iterator->Owner, iterator->World) == 0) {
                iterator->Phase = AsyncQuiescePhase::Retired;
                iterator = state->Quiesced.erase(iterator);
                static_cast<void>(state->Touch());
            } else {
                ++iterator;
            }
        }
    }
    {
        auto lock = LockTaskGroupMutex(state->Mutex);
        if (state->CanReleaseRetention()) {
            const auto released = state->TakeRetentionReservation();
            if (released.IsValid()) BlockedArenas().Release(released);
        }
    }
    return report;
}

Result<AsyncTaskGroupSnapshot> AsyncTaskGroupRuntime::Query(
    AsyncTaskGroupHandle handle) const {
    auto state = _state;
    auto lock = LockTaskGroupMutex(state->Mutex);
    const auto* group = state->Find(handle);
    if (group == nullptr) {
        return Result<AsyncTaskGroupSnapshot>::Failure(
            "async.task_group_handle_stale",
            "The TaskGroup handle does not identify a live Host record.");
    }
    AsyncTaskGroupSnapshot snapshot;
    snapshot.Handle = group->Handle;
    snapshot.State = group->State;
    snapshot.Owner = group->Owner;
    snapshot.World = group->World;
    snapshot.ParentCommand = group->ParentCommand;
    snapshot.ParentWork = group->ParentWork;
    snapshot.ParentGroup = group->ParentGroup;
    snapshot.NestingDepth = group->NestingDepth;
    snapshot.StateRevision = group->StateRevision;
    snapshot.LastStateChange = group->LastStateChange;
    snapshot.BudgetBytes = group->BudgetBytes;
    snapshot.PendingTasks = group->PendingTasks;
    snapshot.Dispatchers = group->Dispatchers;
    snapshot.PayloadCleanupPending = group->ReleasingPayloads && !group->PayloadsDropped;
    snapshot.ParentTask = group->ParentTask;
    snapshot.CancelReason = group->CancelReason;
    snapshot.ExecutionSet = group->ExecutionSet;
    snapshot.PlanGeneration = group->PlanGeneration;
    snapshot.Partition = group->Partition;
    snapshot.OriginEpoch = group->OriginEpoch;
    snapshot.Grant = group->Grant;
    snapshot.Tasks.reserve(group->TaskRecords.size());
    for (const auto& task : group->TaskRecords) {
        snapshot.Tasks.push_back(task.View);
    }
    return Result<AsyncTaskGroupSnapshot>::Success(std::move(snapshot));
}

bool AsyncTaskGroupRuntime::HasRetirementBlocker(
    ModuleGenerationOwner owner,
    AsyncWorldIdentity world,
    std::uint64_t executionSet,
    std::uint64_t planGeneration,
    std::uint64_t partition) const noexcept {
    auto state = _state;
    auto lock = LockTaskGroupMutex(state->Mutex);
    const bool blocked = state->PhysicalBlockers(owner, world, executionSet, planGeneration, partition) != 0 || std::any_of(
        state->Groups.begin(), state->Groups.end(), [&](const auto& slot) {
            return slot.Record != nullptr &&
                   (!owner.IsValid() || slot.Record->Owner == owner) &&
                   (!world.IsValid() || slot.Record->World == world) &&
                   (executionSet == 0 ||
                    slot.Record->ExecutionSet == executionSet) &&
                   (planGeneration == 0 ||
                    slot.Record->PlanGeneration == planGeneration) &&
                   (partition == 0 || slot.Record->Partition == partition);
        });
    if (blocked) {
        state->AddDiagnostic(AsyncTaskDiagnosticKind::RetirementBlocked);
    }
    return blocked;
}

AsyncTaskGroupRuntimeSnapshot AsyncTaskGroupRuntime::Snapshot() const {
    auto state = _state;
    auto lock = LockTaskGroupMutex(state->Mutex);
    AsyncTaskGroupRuntimeSnapshot snapshot;
    snapshot.Provider = state->Provider;
    snapshot.Revision = state->Revision;
    snapshot.LastProgress = state->LastProgress;
    snapshot.BudgetBytes = state->BudgetBytes;
    snapshot.QueuedTasks = state->QueuedTasks;
    snapshot.ShuttingDown = state->ShuttingDown;
    snapshot.Diagnostics = state->Diagnostics;
    {
        auto capacityLock = LockTaskGroupMutex(state->Physical->Mutex);
        snapshot.PhysicalShellCapacity = state->Physical->OrdinaryCapacity;
        snapshot.PhysicalShells = state->Physical->OrdinaryUsed + state->Physical->CleanupUsed;
        snapshot.CleanupShellCapacity = state->Physical->Slots.size() - state->Physical->OrdinaryCapacity;
        snapshot.CleanupShellReservations = state->Physical->CleanupReserved;
        snapshot.PhysicalShellRejections = state->Physical->Rejections;
        snapshot.PhysicalOwners = state->Physical->OutstandingOwners.load(std::memory_order_acquire);
    }
    snapshot.Groups.reserve(state->Groups.size());
    for (const auto& slot : state->Groups) {
        if (slot.Record == nullptr) continue;
        const auto& group = *slot.Record;
        AsyncTaskGroupSnapshot groupSnapshot;
        groupSnapshot.Handle = group.Handle;
        groupSnapshot.State = group.State;
        groupSnapshot.Owner = group.Owner;
        groupSnapshot.World = group.World;
        groupSnapshot.ParentCommand = group.ParentCommand;
        groupSnapshot.ParentWork = group.ParentWork;
        groupSnapshot.ParentGroup = group.ParentGroup;
        groupSnapshot.NestingDepth = group.NestingDepth;
        groupSnapshot.StateRevision = group.StateRevision;
        groupSnapshot.LastStateChange = group.LastStateChange;
        groupSnapshot.BudgetBytes = group.BudgetBytes;
        groupSnapshot.PendingTasks = group.PendingTasks;
        groupSnapshot.Dispatchers = group.Dispatchers;
        groupSnapshot.PayloadCleanupPending = group.ReleasingPayloads && !group.PayloadsDropped;
        groupSnapshot.ParentTask = group.ParentTask;
        snapshot.ActiveDispatchers += group.Dispatchers;
        groupSnapshot.CancelReason = group.CancelReason;
        groupSnapshot.ExecutionSet = group.ExecutionSet;
        groupSnapshot.PlanGeneration = group.PlanGeneration;
        groupSnapshot.Partition = group.Partition;
        groupSnapshot.OriginEpoch = group.OriginEpoch;
        groupSnapshot.Tasks.reserve(group.TaskRecords.size());
        for (const auto& task : group.TaskRecords) {
            groupSnapshot.Tasks.push_back(task.View);
        }
        snapshot.Groups.push_back(std::move(groupSnapshot));
    }
    return snapshot;
}

void identity_test::Access::Seed(AsyncTaskGroupRuntime& runtime,
    std::uint32_t generation) {
    auto& state = *runtime._state;
    auto lock = LockTaskGroupMutex(state.Mutex);
    for (auto& slot : state.Groups) if (!slot.Record) slot.Generation = generation;
    state.NextQuiesceGeneration = generation;
    state.NextQuiesceIndex = std::numeric_limits<std::uint32_t>::max() - 2;
}

}  // namespace tye
