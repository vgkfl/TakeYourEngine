#ifndef TYE_CORE_RESOURCE_DETAIL_RESOURCE_PAYLOAD_ACCESS_HPP
#define TYE_CORE_RESOURCE_DETAIL_RESOURCE_PAYLOAD_ACCESS_HPP

#include <condition_variable>
#include <cstddef>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManagerTestHooks.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceSynchronization.hpp>

namespace tye::detail {

// Content admission belongs to a payload version, not an OS thread. The
// move-only unique_lock/shared_lock wrappers own individual admissions and
// may return them on the execution cleanup thread. No state mutex survives
// admission or is held while resource/provider code runs.
class ResourcePayloadAccess final {
public:
    ResourcePayloadAccess() = default;
    ResourcePayloadAccess(const ResourcePayloadAccess&) = delete;
    ResourcePayloadAccess& operator=(const ResourcePayloadAccess&) = delete;

    void lock_shared() {
        auto lock = Lock();
        Wait(lock, [&] { return !_writer; });
        if (_readers == std::numeric_limits<std::size_t>::max())
            throw std::overflow_error("Resource payload reader count exhausted.");
        ++_readers;
    }

    [[nodiscard]] bool try_lock_shared() {
        // Wait only for fixed internal state operations, never for writer
        // content. Compatible readers must not fail on bookkeeping contention.
        auto lock = Lock();
        if (_writer || _readers == std::numeric_limits<std::size_t>::max()) return false;
        ++_readers;
        return true;
    }

    void unlock_shared() noexcept {
        bool last = false;
        {
            auto lock = Lock();
            // Only a live move-only admission may call this method.
            if (!_readers) std::terminate();
            last = --_readers == 0;
        }
        if (last) _wake.notify_all();
    }

    void lock() {
        auto lock = Lock();
        Wait(lock, [&] { return !_writer && !_readers; });
        _writer = true;
    }

    [[nodiscard]] bool try_lock() {
        auto lock = Lock(true);
        if (!lock.owns_lock() || _writer || _readers) return false;
        _writer = true;
        return true;
    }

    void unlock() noexcept {
        {
            auto lock = Lock();
            if (!_writer) std::terminate();
            _writer = false;
        }
        _wake.notify_all();
    }

private:
    std::unique_lock<std::mutex> Lock(bool tryOnly = false) {
        return tryOnly
            ? TryLockResourceMutex(_mutex, resource_manager_test::ResourceMutex::PayloadAccess)
            : LockResourceMutex(_mutex, resource_manager_test::ResourceMutex::PayloadAccess);
    }
    template<class Predicate> void Wait(std::unique_lock<std::mutex>& lock, Predicate ready) {
        try {
            _wake.wait(lock, [&] {
                if (ready()) return true;
                if (const auto hook = resource_manager_test::ResourcePayloadWaitHookForTesting.load(std::memory_order_acquire))
                    hook(&_wake);
                return false;
            });
        } catch (const std::system_error&) {
            FailResourceSynchronization();
        }
    }
    friend bool resource_manager_test::TryWithPayloadAdmissionMutex(
        ResourceManager&, ResourceSlotHandle,
        void (*)(void*, std::size_t, bool) noexcept, void*);
    // Waiting writers do not bar additional reads: a current reader can take
    // another synchronous read without self-deadlock. No FIFO/fairness promise.
    std::mutex _mutex;
    std::condition_variable _wake;
    std::size_t _readers = 0;
    bool _writer = false;
};

} // namespace tye::detail
#endif
