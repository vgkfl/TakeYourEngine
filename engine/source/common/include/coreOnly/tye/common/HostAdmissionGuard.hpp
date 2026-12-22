#pragma once

#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <system_error>

namespace tye {
// Internal original-owner route. Pin owns the lock and opaque check context;
// consumers never inspect the provider's lifecycle representation.
struct HostAdmissionRoute final {
    std::shared_ptr<const void> Pin;
    std::mutex* Mutex = nullptr;
    bool (*Active)(const void*) noexcept = nullptr;
    bool IsValid() const noexcept { return Pin && Mutex && Active; }
    bool SameOwner(const HostAdmissionRoute& other) const noexcept {
        return Mutex == other.Mutex && Pin.get() == other.Pin.get() && Active == other.Active &&
            !Pin.owner_before(other.Pin) && !other.Pin.owner_before(Pin);
    }
};

namespace host_admission_test {
// Default-null original route/mutex acquisition seam. Isolated Host facility
// fault probes only; no callback or state is exposed in an installed SDK.
using LockHook = void (*)(const HostAdmissionRoute&);
inline std::atomic<LockHook> ActiveLockHook{nullptr};
inline void SetLockHook(LockHook hook) noexcept {
    ActiveLockHook.store(hook, std::memory_order_release);
}
}

// Routes must already be unique and strictly sorted by lock identity. The
// recipe pins them for the entire guard lifetime. On partial failure, locks are
// released when the guard is destroyed (not when Active returns false). Callers
// must destroy it before cleanup. No manual unlock protocol or allocation.
class HostAdmissionGuard final {
public:
    static constexpr std::size_t Capacity = 64;
    explicit HostAdmissionGuard(std::span<const HostAdmissionRoute> routes) {
        if (routes.size() > Capacity) return;
        for (std::size_t i = 0; i < routes.size(); ++i) {
            const auto& route = routes[i];
            if (!route.IsValid() || (i && !std::less<std::mutex*>{}(routes[i - 1].Mutex, route.Mutex))) return;
            _locks[i] = LockMutex(route);
            if (!route.Active(route.Pin.get())) return;
        }
        _active = true;
    }
    HostAdmissionGuard(const HostAdmissionGuard&) = delete;
    HostAdmissionGuard& operator=(const HostAdmissionGuard&) = delete;
    bool Active() const noexcept { return _active; }
private:
    static std::unique_lock<std::mutex> LockMutex(const HostAdmissionRoute& route) {
        try {
            if (const auto hook = host_admission_test::ActiveLockHook.load(std::memory_order_acquire)) hook(route);
            return std::unique_lock<std::mutex>(*route.Mutex);
        } catch (const std::system_error&) {
            // The original provider mutex is shared through this route. Stop
            // here before a group/task Prepare catch can downgrade its failure.
            std::fputs("TYE fatal: Host admission synchronization failed.\n", stderr);
            std::abort();
        }
    }
    std::array<std::unique_lock<std::mutex>, Capacity> _locks;
    bool _active = false;
};
}
