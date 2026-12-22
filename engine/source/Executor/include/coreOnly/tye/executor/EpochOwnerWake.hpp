#pragma once

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <tuple>
#include <vector>
#include <ModuleManager/include/Interface/tye/module/ExecutionLocationCApi.h>

namespace tye {

struct EpochOwnerWakeIdentity final {
    std::uint64_t ExecutionSet = 0;
    std::uint64_t PlanGeneration = 0;
    std::uint64_t Partition = 0;
    std::uint64_t Epoch = 0;
};

// Bound before graph start. Directory identities are pinned by the epoch's
// compiled grants; this gate retains no module callback or service pointer.
class EpochOwnerWake final {
public:
    struct Target final {
        const void* Directory = nullptr;
        TyeAbiOpaqueHandle Location{};
        std::uint64_t Partition = 0;
    };

    EpochOwnerWake(std::mutex& mutex, std::condition_variable& condition,
        std::uint64_t executionSet, std::uint64_t planGeneration,
        std::uint64_t epoch) noexcept
        : _mutex(mutex), _condition(condition), _executionSet(executionSet),
          _planGeneration(planGeneration), _epoch(epoch) {}

    void Bind(Target target) { _targets.push_back(target); }
    void Freeze() {
        std::sort(_targets.begin(), _targets.end(), Less);
        _targets.erase(std::unique(_targets.begin(), _targets.end(),
            [](const Target& left, const Target& right) {
                return !Less(left, right) && !Less(right, left);
            }), _targets.end());
    }

    bool Notify(EpochOwnerWakeIdentity identity, const void* directory,
        TyeAbiOpaqueHandle location) noexcept {
        if (identity.ExecutionSet != _executionSet ||
            identity.PlanGeneration != _planGeneration || identity.Epoch != _epoch ||
            !std::binary_search(_targets.begin(), _targets.end(),
                Target{directory, location, identity.Partition}, Less)) return false;
        {
            std::lock_guard lock(_mutex);
            if (_closed) return false;
            ++_revision;
        }
        _condition.notify_one();
        return true;
    }

    std::uint64_t Snapshot() const noexcept {
        std::lock_guard lock(_mutex);
        return _revision;
    }

    template<class Pump, class Done, class HasTask>
    std::unique_lock<std::mutex> PumpAndWait(Pump&& pump, bool hasDirectories,
        Done&& done, HasTask&& hasTask,
        std::chrono::nanoseconds fallback = std::chrono::milliseconds(1)) {
        const auto beforePump = Snapshot();
        pump();
        std::unique_lock lock(_mutex);
        Wait(lock, beforePump, hasDirectories, done, hasTask, fallback);
        return lock;
    }

    template<class Done, class HasTask>
    void Wait(std::unique_lock<std::mutex>& lock, std::uint64_t beforePump,
        bool hasDirectories, Done&& done, HasTask&& hasTask,
        std::chrono::nanoseconds fallback = std::chrono::milliseconds(1)) {
        const auto ready = [&] {
            return done() || hasTask() || _revision != beforePump;
        };
        if (hasDirectories) _condition.wait_for(lock, fallback, ready);
        else _condition.wait(lock, ready);
    }

    void Close() noexcept {
        {
            std::lock_guard lock(_mutex);
            if (_closed) return;
            _closed = true;
            ++_revision;
        }
        _condition.notify_all();
    }

private:
    static bool Less(const Target& left, const Target& right) noexcept {
        if (left.Directory != right.Directory)
            return std::less<const void*>{}(left.Directory, right.Directory);
        return std::tie(left.Partition, left.Location.Provider,
                   left.Location.Index, left.Location.Generation) <
            std::tie(right.Partition, right.Location.Provider,
                right.Location.Index, right.Location.Generation);
    }

    std::mutex& _mutex;
    std::condition_variable& _condition;
    const std::uint64_t _executionSet, _planGeneration, _epoch;
    std::vector<Target> _targets;
    std::uint64_t _revision = 0;
    bool _closed = false;
};

} // namespace tye
