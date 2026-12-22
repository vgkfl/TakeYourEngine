#include "RetainedHostRootRegistry.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <new>
#include <thread>
#include <utility>

namespace tye::bootstrap {

class RetainedHostRootSession final : public std::enable_shared_from_this<RetainedHostRootSession> {
public:
    bool Sealed = false; // Protected by the process registry mutex.

    static std::uint32_t Reserve(void*, HostRetainedRootToken*, StartMethodError*) noexcept;
    static std::uint32_t Retain(void*, HostRetainedRootToken,
        std::shared_ptr<void>, ReapHostRetainedRootFunction,
        FinalizeHostRetainedRootFunction, std::shared_ptr<const void>,
        StartMethodError*) noexcept;
    static void Release(void*, HostRetainedRootToken) noexcept;
    static void Notify(void*) noexcept;
};

namespace {

void CopyText(
    char* target,
    std::size_t capacity,
    const char* value) noexcept {
    if (target == nullptr || capacity == 0) return;
    std::size_t count = 0;
    if (value != nullptr) {
        while (count + 1 < capacity && value[count] != '\0') ++count;
    }
    for (std::size_t index = 0; index < count; ++index) {
        target[index] = value[index];
    }
    target[count] = '\0';
}

void SetError(
    StartMethodError* error,
    const char* code,
    const char* message) noexcept {
    if (error == nullptr) return;
    CopyText(error->Code, sizeof(error->Code), code);
    CopyText(error->Message, sizeof(error->Message), message);
}

class RetainedHostRootRegistry final {
public:
    static constexpr std::size_t Capacity = 8;
    static constexpr auto RetryInterval = std::chrono::milliseconds(5);

    RetainedHostRootRegistry() noexcept = default;

    HostRetainedRootServices Services() noexcept {
        return HostRetainedRootServices{
            this,
            &ReserveAdapter,
            &RetainAdapter,
            &ReleaseAdapter,
            &NotifyAdapter,
        };
    }

    std::uint32_t Reserve(
        HostRetainedRootToken* output,
        StartMethodError* error,
        std::shared_ptr<RetainedHostRootSession> session = {}) noexcept {
        if (output == nullptr) {
            SetError(
                error,
                "runtime.host_root_reservation_invalid",
                "The Host retained-root reservation output is missing.");
            return 0;
        }
        *output = {};
        std::scoped_lock lock(_mutex);
        if (_processStopping) {
            SetError(
                error,
                "runtime.host_root_service_stopping",
                "The Host retained-root service is stopping.");
            return 0;
        }
        if (session && session->Sealed) {
            SetError(error, "runtime.host_root_session_sealed",
                "The StartMethod execution has already returned.");
            return 0;
        }
        if (!_workerRunning && _worker.joinable()) {
            if (_worker.get_id() == std::this_thread::get_id()) {
                SetError(
                    error,
                    "runtime.host_root_service_self_join",
                    "The Host retained-root service cannot restart itself.");
                return 0;
            }
            try {
                _worker.join();
            } catch (...) {
                SetError(
                    error,
                    "runtime.host_root_service_join_failed",
                    "The Host could not join its completed retained-root service.");
                return 0;
            }
        }
        auto* slot = FindAvailableLocked();
        if (slot == nullptr) {
            ++_capacityFailures;
            SetError(
                error,
                "runtime.host_root_capacity_exhausted",
                "The bounded Host retained-root registry exhausted its capacity.");
            return 0;
        }
        if (!StartWorkerLocked()) {
            SetError(
                error,
                "runtime.host_root_service_unavailable",
                "The Host could not start its retained-root retirement service.");
            return 0;
        }
        slot->Reserved = true;
        slot->Session = std::move(session);
        ++_reserved;
        *output = HostRetainedRootToken{
            static_cast<std::uint32_t>(slot - _slots.data()),
            slot->Generation,
            PolicyRevision,
        };
        WakeLocked();
        return 1;
    }

    std::uint32_t Retain(
        HostRetainedRootToken token,
        std::shared_ptr<void> state,
        ReapHostRetainedRootFunction reap,
        FinalizeHostRetainedRootFunction finalize,
        std::shared_ptr<const void> codeLifetime,
        StartMethodError* error,
        const RetainedHostRootSession* session = nullptr) noexcept {
        std::scoped_lock lock(_mutex);
        if (!MatchesReservationLocked(token) || state == nullptr ||
            reap == nullptr || codeLifetime == nullptr ||
            (session && _slots[token.Index].Session.get() != session)) {
            SetError(
                error,
                "runtime.host_root_retention_invalid",
                "The Host rejected an invalid retained-root ownership transfer.");
            return 0;
        }
        auto& slot = _slots[token.Index];
        slot.Value.State = std::move(state);
        slot.Value.CodeLifetime = std::move(codeLifetime);
        slot.Value.Reap = reap;
        slot.Value.Finalize = finalize;
        slot.Reserved = false;
        --_reserved;
        ++_resident;
        ++_retained;
        WakeLocked();
        return 1;
    }

    void Release(HostRetainedRootToken token,
                 const RetainedHostRootSession* session = nullptr) noexcept {
        std::scoped_lock lock(_mutex);
        if (!MatchesReservationLocked(token) ||
            (session && _slots[token.Index].Session.get() != session)) return;
        auto& slot = _slots[token.Index];
        slot.Reserved = false;
        slot.Session.reset();
        --_reserved;
        AdvanceGeneration(slot.Generation);
        WakeLocked();
    }

    void NotifyProgress() noexcept {
        std::scoped_lock lock(_mutex);
        WakeLocked();
    }

    void Seal(const std::shared_ptr<RetainedHostRootSession>& session) noexcept {
        if (!session) return;
        std::scoped_lock lock(_mutex);
        session->Sealed = true;
        WakeLocked();
    }

    bool Idle(const std::shared_ptr<RetainedHostRootSession>& session) const noexcept {
        if (!session) return true;
        std::scoped_lock lock(_mutex);
        return IdleLocked(session.get());
    }

    Result<void> Join(const std::shared_ptr<RetainedHostRootSession>& session,
                      std::chrono::steady_clock::time_point deadline) noexcept {
        if (!session) return Result<void>::Success();
        std::unique_lock lock(_mutex);
        if (!session->Sealed)
            return Result<void>::Failure("runtime.host_root_session_open",
                "A StartMethod execution must return before its roots can join.");
        if (!_condition.wait_until(lock, deadline,
                [&] { return IdleLocked(session.get()); }))
            return Result<void>::Failure("runtime.host_root_retirement_blocked",
                "The StartMethod's retained roots have not completed finalization.");
        return Result<void>::Success();
    }

    RetainedHostRootSnapshot Snapshot() const noexcept {
        std::scoped_lock lock(_mutex);
        std::size_t callbacks = 0;
        for (const auto& slot : _slots) if (slot.Running) ++callbacks;
        return RetainedHostRootSnapshot{
            Capacity,
            _reserved,
            _resident,
            _retained,
            _reaped,
            _codeLifetimesReleased,
            _capacityFailures,
            _workerStarts,
            _workerStops,
            _pumpPasses,
            PolicyRevision,
            _workerRunning,
            _processStopping,
            callbacks,
            _processStopping ? callbacks : 0,
        };
    }

    void StopForProcessExit() noexcept {
        std::thread worker;
        {
            std::unique_lock lock(_mutex);
            if (_processStopping) return;
            _processStopping = true;
            WakeLocked();
            // The heap-owned registry (including joinable callback workers and
            // their full roots/DSOs) survives process exit. Never move a live
            // worker into a stack owner whose destructor could terminate.
            if (_worker.get_id() == std::this_thread::get_id() ||
                !_condition.wait_for(lock, std::chrono::milliseconds(100),
                                      [&] { return !_workerRunning; })) return;
            if (_worker.joinable()) worker = std::move(_worker);
        }
        if (worker.joinable()) {
            try {
                worker.join();
            } catch (...) {
                std::terminate();
            }
        }
    }

private:
    struct Entry final {
        std::shared_ptr<void> State;
        std::shared_ptr<const void> CodeLifetime;
        ReapHostRetainedRootFunction Reap = nullptr;
        FinalizeHostRetainedRootFunction Finalize = nullptr;
    };

    struct Slot final {
        std::uint32_t Generation = 1;
        bool Reserved = false;
        std::shared_ptr<RetainedHostRootSession> Session;
        Entry Value;
        std::thread CallbackWorker;
        bool Running = false;
        bool CleanupDone = false;
        bool Release = false;
        bool Finalize = false;
        bool Done = false;
        std::chrono::steady_clock::time_point NextAttempt{};
    };

    static std::uint32_t ReserveAdapter(
        void* context,
        HostRetainedRootToken* output,
        StartMethodError* error) noexcept {
        return static_cast<RetainedHostRootRegistry*>(context)->Reserve(
            output, error);
    }

    static std::uint32_t RetainAdapter(
        void* context,
        HostRetainedRootToken token,
        std::shared_ptr<void> state,
        ReapHostRetainedRootFunction reap,
        FinalizeHostRetainedRootFunction finalize,
        std::shared_ptr<const void> codeLifetime,
        StartMethodError* error) noexcept {
        return static_cast<RetainedHostRootRegistry*>(context)->Retain(
            token,
            std::move(state),
            reap,
            finalize,
            std::move(codeLifetime),
            error);
    }

    static void ReleaseAdapter(
        void* context,
        HostRetainedRootToken token) noexcept {
        static_cast<RetainedHostRootRegistry*>(context)->Release(token);
    }

    static void NotifyAdapter(void* context) noexcept {
        static_cast<RetainedHostRootRegistry*>(context)->NotifyProgress();
    }

    Slot* FindAvailableLocked() noexcept {
        for (auto& slot : _slots) {
            if (!slot.Running && !slot.Reserved && slot.Generation != 0 &&
                slot.Value.State == nullptr) return &slot;
        }
        return nullptr;
    }

    bool MatchesReservationLocked(HostRetainedRootToken token) const noexcept {
        return token.IsValid() && token.PolicyRevision == PolicyRevision &&
               token.Index < _slots.size() && _slots[token.Index].Reserved &&
               _slots[token.Index].Generation == token.Generation;
    }

    bool IdleLocked(const RetainedHostRootSession* session) const noexcept {
        for (const auto& slot : _slots)
            if (slot.Session.get() == session) return false;
        return true;
    }

    static void AdvanceGeneration(std::uint32_t& generation) noexcept {
        ++generation;
    }

    void WakeLocked() noexcept {
        ++_revision;
        if (_revision == 0) _revision = 1;
        _condition.notify_all();
    }

    bool StartWorkerLocked() noexcept {
        if (_workerRunning) return true;
        if (_worker.joinable() || _processStopping) return false;
        try {
            _workerRunning = true;
            _worker = std::thread([this] { WorkerLoop(); });
            ++_workerStarts;
            return true;
        } catch (...) {
            _workerRunning = false;
            return false;
        }
    }

    void RunCallback(std::size_t index) noexcept {
        auto& slot = _slots[index];
        if (slot.Value.Reap(slot.Value.State)) {
            // Arbitrary root destruction stays on this slot's worker too.
            // Keep its DSO pinned until destruction and finalization return.
            slot.Value.State.reset();
            std::unique_lock lock(_mutex);
            slot.CleanupDone = true;
            _condition.notify_all();
            _condition.wait(lock, [&] { return slot.Release || _processStopping; });
            if (_processStopping) {
                // Do not finalize or unload code during process quarantine.
                slot.Done = true;
                _condition.notify_all();
                return;
            }
            const bool finalize = slot.Finalize;
            lock.unlock();
            if (finalize && slot.Value.Finalize != nullptr) slot.Value.Finalize();
            slot.Value.CodeLifetime.reset();
            lock.lock();
            ++_codeLifetimesReleased;
        }
        std::lock_guard lock(_mutex);
        slot.Done = true;
        _condition.notify_all();
    }

    bool HasJobsLocked() const noexcept {
        for (const auto& slot : _slots) if (slot.Running) return true;
        return false;
    }

    bool HasCompletionLocked() const noexcept {
        for (const auto& slot : _slots)
            if (slot.Running && (slot.Done || (slot.CleanupDone && !slot.Release))) return true;
        return false;
    }

    bool HasRetryLocked() const noexcept {
        for (const auto& slot : _slots)
            if (!slot.Running && !slot.Reserved && slot.Value.State != nullptr) return true;
        return false;
    }

    void Pump() noexcept {
        std::unique_lock lock(_mutex);
        ++_pumpPasses;
        for (std::size_t index = 0; index < _slots.size(); ++index) {
            if (_processStopping) return;
            auto& slot = _slots[index];
            if (slot.Running && slot.CleanupDone && !slot.Release) {
                --_resident;
                ++_reaped;
                slot.Finalize = _resident == 0 && _reserved == 0;
                slot.Release = true;
                _condition.notify_all();
            }
            if (slot.Running && slot.Done) {
                auto worker = std::move(slot.CallbackWorker);
                lock.unlock();
                worker.join();
                lock.lock();
                slot.Running = false;
                if (slot.CleanupDone) {
                    slot.Value = {};
                    slot.Session.reset();
                    AdvanceGeneration(slot.Generation);
                    _condition.notify_all();
                }
                slot.CleanupDone = slot.Release = slot.Finalize = slot.Done = false;
                slot.NextAttempt = std::chrono::steady_clock::now() + RetryInterval;
            }
            if (!_processStopping && !slot.Running && !slot.Reserved &&
                slot.Value.State != nullptr && std::chrono::steady_clock::now() >= slot.NextAttempt) {
                try {
                    slot.Running = true;
                    slot.CallbackWorker = std::thread([this, index] { RunCallback(index); });
                } catch (...) {
                    slot.Running = false;
                    slot.NextAttempt = std::chrono::steady_clock::now() + RetryInterval;
                }
            }
        }
    }

    void WorkerLoop() noexcept {
        std::unique_lock lock(_mutex);
        auto observed = _revision;
        while (!_processStopping) {
            if (_resident == 0 && _reserved == 0 && !HasJobsLocked()) break;
            if (!HasRetryLocked()) {
                _condition.wait(lock, [&] {
                    return _processStopping || _revision != observed || HasCompletionLocked();
                });
            } else {
                _condition.wait_for(lock, RetryInterval, [&] {
                    return _processStopping || _revision != observed || HasCompletionLocked();
                });
            }
            if (_processStopping) break;
            observed = _revision;
            if (_resident == 0 && !HasJobsLocked()) continue;
            lock.unlock();
            Pump();
            lock.lock();
            observed = _revision;
        }
        _workerRunning = false;
        ++_workerStops;
        _condition.notify_all();
    }

    static constexpr std::uint64_t PolicyRevision = 1;
    mutable std::mutex _mutex;
    std::condition_variable _condition;
    std::thread _worker;
    std::array<Slot, Capacity> _slots{};
    std::uint64_t _revision = 1;
    std::size_t _reserved = 0;
    std::size_t _resident = 0;
    std::size_t _retained = 0;
    std::size_t _reaped = 0;
    std::size_t _codeLifetimesReleased = 0;
    std::size_t _capacityFailures = 0;
    std::size_t _workerStarts = 0;
    std::size_t _workerStops = 0;
    std::size_t _pumpPasses = 0;
    bool _workerRunning = false;
    bool _processStopping = false;
};

RetainedHostRootRegistry*& RegistryPointer() noexcept {
    static RetainedHostRootRegistry* registry = nullptr;
    return registry;
}

void StopRegistryAtProcessExit() noexcept {
    auto* registry = RegistryPointer();
    if (registry != nullptr) registry->StopForProcessExit();
}

RetainedHostRootRegistry& Registry() noexcept {
    static RetainedHostRootRegistry* registry = []() noexcept {
        auto* value = new (std::nothrow) RetainedHostRootRegistry();
        if (value == nullptr) std::terminate();
        RegistryPointer() = value;
        if (std::atexit(&StopRegistryAtProcessExit) != 0) std::terminate();
        return value;
    }();
    return *registry;
}

}  // namespace

std::uint32_t RetainedHostRootSession::Reserve(
    void* context, HostRetainedRootToken* output,
    StartMethodError* error) noexcept {
    auto* session = static_cast<RetainedHostRootSession*>(context);
    auto owner = session ? session->weak_from_this().lock() : nullptr;
    if (!owner) {
        SetError(error, "runtime.host_root_session_invalid",
            "The Host retained-root session is no longer available.");
        return 0;
    }
    return Registry().Reserve(output, error, std::move(owner));
}

std::uint32_t RetainedHostRootSession::Retain(
    void* context, HostRetainedRootToken token, std::shared_ptr<void> state,
    ReapHostRetainedRootFunction reap,
    FinalizeHostRetainedRootFunction finalize,
    std::shared_ptr<const void> codeLifetime,
    StartMethodError* error) noexcept {
    return Registry().Retain(token, std::move(state), reap, finalize,
        std::move(codeLifetime), error,
        static_cast<RetainedHostRootSession*>(context));
}

void RetainedHostRootSession::Release(
    void* context, HostRetainedRootToken token) noexcept {
    Registry().Release(token, static_cast<RetainedHostRootSession*>(context));
}

void RetainedHostRootSession::Notify(void*) noexcept {
    Registry().NotifyProgress();
}

std::shared_ptr<RetainedHostRootSession>
OpenRetainedHostRootSession() noexcept {
    try {
        return std::make_shared<RetainedHostRootSession>();
    } catch (...) {
        return {};
    }
}

HostRetainedRootServices RetainedHostRootServicesForSession(
    const std::shared_ptr<RetainedHostRootSession>& session) noexcept {
    return session ? HostRetainedRootServices{session.get(),
        &RetainedHostRootSession::Reserve, &RetainedHostRootSession::Retain,
        &RetainedHostRootSession::Release, &RetainedHostRootSession::Notify}
        : HostRetainedRootServices{};
}

void SealRetainedHostRootSession(
    const std::shared_ptr<RetainedHostRootSession>& session) noexcept {
    Registry().Seal(session);
}

bool RetainedHostRootSessionIdle(
    const std::shared_ptr<RetainedHostRootSession>& session) noexcept {
    return Registry().Idle(session);
}

Result<void> JoinRetainedHostRootSession(
    const std::shared_ptr<RetainedHostRootSession>& session,
    std::chrono::steady_clock::time_point deadline) noexcept {
    return Registry().Join(session, deadline);
}

HostRetainedRootServices RetainedHostRootServicesForProcess() noexcept {
    return Registry().Services();
}

RetainedHostRootSnapshot SnapshotRetainedHostRoots() noexcept {
    return Registry().Snapshot();
}

RetainedHostRootSnapshot
RetainedHostRootRegistrySnapshotForTesting() noexcept {
    return SnapshotRetainedHostRoots();
}

void NotifyRetainedHostRootProgressForTesting() noexcept {
    Registry().NotifyProgress();
}

}  // namespace tye::bootstrap
