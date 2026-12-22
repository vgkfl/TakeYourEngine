#ifndef TYE_CORE_RESOURCE_SYNCHRONIZATION_HPP
#define TYE_CORE_RESOURCE_SYNCHRONIZATION_HPP

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <system_error>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManagerTestHooks.hpp>

namespace tye::resource_manager_test {
inline std::atomic<ResourceMutexHook> ResourceMutexHookForTesting{nullptr};
inline std::atomic<ResourcePayloadWaitHook> ResourcePayloadWaitHookForTesting{nullptr};
inline std::atomic<ResourceProviderWaitHook> ResourceProviderWaitHookForTesting{nullptr};
inline void SetResourceProviderWaitHook(ResourceProviderWaitHook hook) noexcept {
    ResourceProviderWaitHookForTesting.store(hook, std::memory_order_release);
}
inline void SetResourcePayloadWaitHook(ResourcePayloadWaitHook hook) noexcept {
    ResourcePayloadWaitHookForTesting.store(hook, std::memory_order_release);
}
inline void SetResourceMutexHook(ResourceMutexHook hook) noexcept {
    ResourceMutexHookForTesting.store(hook, std::memory_order_release);
}
}

namespace tye::detail {
[[noreturn]] inline void FailResourceSynchronization() noexcept {
    std::fputs("TYE fatal: Host resource synchronization failed.\n", stderr);
    std::abort();
}
// The original state still owns the original std::mutex/recursive_mutex.
// Deferred guards and explicit re-locks use the same acquisition boundary.
template<class Mutex>
bool AcquireResourceMutex(std::unique_lock<Mutex>& lock,
    resource_manager_test::ResourceMutex kind, bool tryOnly) {
    try {
        if (const auto hook = resource_manager_test::ResourceMutexHookForTesting.load(std::memory_order_acquire))
            hook(kind, lock.mutex(), tryOnly);
        if (tryOnly) return lock.try_lock();
        lock.lock();
        return true;
    } catch (const std::system_error&) {
        // Distinguish a broken Host facility from ordinary contention/OOM,
        // before snapshot, allocator or ABI recovery can downgrade it.
        FailResourceSynchronization();
    }
}

template<class Mutex>
std::unique_lock<Mutex> LockResourceMutex(Mutex& mutex, resource_manager_test::ResourceMutex kind) {
    std::unique_lock<Mutex> lock(mutex, std::defer_lock);
    static_cast<void>(AcquireResourceMutex(lock, kind, false));
    return lock;
}

template<class Mutex>
std::unique_lock<Mutex> TryLockResourceMutex(Mutex& mutex, resource_manager_test::ResourceMutex kind) {
    std::unique_lock<Mutex> lock(mutex, std::defer_lock);
    static_cast<void>(AcquireResourceMutex(lock, kind, true));
    return lock;
}
}
#endif
