#ifndef TYE_CORE_EXECUTOR_EXTERNAL_WORK_SOURCE_HPP
#define TYE_CORE_EXECUTOR_EXTERNAL_WORK_SOURCE_HPP
#include <atomic>
#include <Executor/include/coreOnly/tye/executor/AsyncTaskGroupRuntime.hpp>
#include <memory>
#include <ModuleSdk/include/Interface/tye/common/WorkCApi.h>
#include <ModuleSdk/include/Support/tye/common/Result.hpp>
namespace tye {
// Host-owned registration, with one external source per admitted work. Callbacks
// run only in WorkerArena trampolines, outside domain locks with a Host pin.
class ExternalWorkSource final : public std::enable_shared_from_this<ExternalWorkSource> {
public:
    static Result<std::shared_ptr<ExternalWorkSource>> Prepare(
        const TyeWorkSourceV1& api, AsyncTaskGroupRuntime* arena, AsyncTaskGroupRequest request) {
        if (api.StructSize != sizeof(api) || api.InterfaceVersion != 1 ||
            api.PollDrained == nullptr || api.RequestCancel == nullptr ||
            api.Release == nullptr || request.CodeLifetime == nullptr || arena == nullptr) {
            return Result<std::shared_ptr<ExternalWorkSource>>::Failure(
                "async.external_source_invalid", "A source needs its versioned adapter, producer pin and shared WorkerArena.");
        }
        try {
            auto source = std::shared_ptr<ExternalWorkSource>(new ExternalWorkSource(api, request.CodeLifetime));
            request.BudgetBytes = sizeof(ExternalWorkSource) + sizeof(std::shared_ptr<const void>);
            auto group = arena->BeginTaskGroupImpl(std::move(request), true);
            if (!group) return Result<std::shared_ptr<ExternalWorkSource>>::Failure(group.GetError());
            source->_arena = arena;
            source->_group = group.Value();
            return Result<std::shared_ptr<ExternalWorkSource>>::Success(std::move(source));
        } catch (...) {
            return Result<std::shared_ptr<ExternalWorkSource>>::Failure(
                "async.external_source_allocation_failed", "Host source registration allocation failed; caller retains the adapter.");
        }
    }
    AsyncExternalSourceState State() const noexcept { return _status.load(std::memory_order_acquire); }
    void Activate() noexcept { _owned = true; }
    ~ExternalWorkSource() {
        if (!_owned && _group.IsValid()) {
            static_cast<void>(_arena->ReleaseRetirementCallbacks(_group));
        }
        // A broken owner abandoning an undrained source cannot unload its code.
        // The pin holder was allocated BEFORE admission, so quarantine allocates
        // nothing. Normal Host roots keep pumping until Poll releases the source.
        if (_owned && !_drained.load(std::memory_order_acquire)) static_cast<void>(_pin.release());
    }
    bool Poll(bool cancel, bool lastAccessDeclared) noexcept {
        if (lastAccessDeclared) _lastAccessDeclared.store(true, std::memory_order_release);
        if (cancel) _cancelRequested.store(true, std::memory_order_release);
        if (_polling.test_and_set(std::memory_order_acquire)) return false;
        struct Unlock { std::atomic_flag& Flag; ~Unlock() { Flag.clear(std::memory_order_release); } } unlock{_polling};
        try {
            if (!_group.IsValid()) return _drained.load(std::memory_order_acquire);
            if (_inFlight) {
                if (!_callbackReturned.load(std::memory_order_acquire)) return false;
                auto status = _arena->Query(_group);
                if (!status || status.Value().PendingTasks != 0) return false;
                _inFlight = false;
            }
            if (_drained.load(std::memory_order_acquire)) {
                auto released = _arena->ReleaseRetirementCallbacks(_group);
                if (!released) {
                    _status.store(AsyncExternalSourceState::Failed, std::memory_order_release);
                    return false; // Preserve the original owner; this is a failed release, not normal Pending.
                }
                if (!released.Value()) return false;
                _group = {};
                _status.store(AsyncExternalSourceState::Drained, std::memory_order_release);
                return true;
            }
            if (_failed.load(std::memory_order_acquire)) return false;
            _callbackReturned.store(false, std::memory_order_release);
            AsyncTaskRequest task;
            task.Instance = shared_from_this();
            task.Invoke = &Dispatch;
            _status.store(AsyncExternalSourceState::CallbackInFlight, std::memory_order_release);
            auto submitted = _arena->Submit(_group, std::move(task));
            if (!submitted) { _status.store(AsyncExternalSourceState::Pending, std::memory_order_release); return false; } // structured internal backpressure; next pump retries
            _inFlight = true;
            return false;
        } catch (...) {
            // Allocation/query failure preserves ownership and can be retried.
            return false;
        }
    }
private:
    static bool Dispatch(void* opaque, const AsyncTaskContext&) noexcept {
        auto& source = *static_cast<ExternalWorkSource*>(opaque);
        try {
            if (source._cancelRequested.load(std::memory_order_acquire) && !source._cancelSent) {
                source._cancelSent = true;
                source._api.RequestCancel(source._api.Context);
            }
            const auto result = source._api.PollDrained(source._api.Context);
            if (result == TYE_WORK_SOURCE_DRAINED &&
                source._lastAccessDeclared.load(std::memory_order_acquire)) {
                source._api.Release(source._api.Context);
                // DSO Poll and Release have completely returned to Host; group
                // pending state still protects this trampoline and its pin.
                source._drained.store(true, std::memory_order_release);
            } else if (result != TYE_WORK_SOURCE_PENDING && result != TYE_WORK_SOURCE_DRAINED) {
                source._failed.store(true, std::memory_order_release);
            }
        } catch (...) { source._failed.store(true, std::memory_order_release); }
        source._status.store(source._failed.load(std::memory_order_acquire) ? AsyncExternalSourceState::Failed :
            source._drained.load(std::memory_order_acquire) ? AsyncExternalSourceState::Drained : AsyncExternalSourceState::Pending,
            std::memory_order_release);
        source._callbackReturned.store(true, std::memory_order_release);
        return true;
    }
    ExternalWorkSource(TyeWorkSourceV1 api, std::shared_ptr<const void> pin)
        : _pin(std::make_unique<std::shared_ptr<const void>>(std::move(pin))), _api(api) {}
    std::unique_ptr<std::shared_ptr<const void>> _pin;
    TyeWorkSourceV1 _api;
    std::atomic_flag _polling = ATOMIC_FLAG_INIT;
    std::atomic<bool> _drained{false};
    std::atomic<AsyncExternalSourceState> _status{AsyncExternalSourceState::Pending};
    bool _owned = false;
    bool _cancelSent = false;
    std::atomic<bool> _failed{false};
    std::atomic<bool> _cancelRequested{false};
    std::atomic<bool> _lastAccessDeclared{false};
    std::atomic<bool> _callbackReturned{false};
    AsyncTaskGroupRuntime* _arena = nullptr;
    AsyncTaskGroupHandle _group;
    bool _inFlight = false;
};
}
#endif
