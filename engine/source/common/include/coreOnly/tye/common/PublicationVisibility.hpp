#ifndef TYE_CORE_COMMON_PUBLICATION_VISIBILITY_HPP
#define TYE_CORE_COMMON_PUBLICATION_VISIBILITY_HPP

// Internal kernel contract. This header is never installed for modules.

#include <memory>
#include <mutex>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <system_error>

namespace tye {

struct PublicationVisibilityGate final {
    std::recursive_mutex Mutex;
};

namespace publication_visibility_test {
// Default null; original gate identity/mode at the actual acquisition. Only
// isolated Host facility probes may throw; never installed for modules.
using LockHook = void (*)(const PublicationVisibilityGate*, bool tryOnly);
inline std::atomic<LockHook> ActiveLockHook{nullptr};
inline void SetLockHook(LockHook hook) noexcept { ActiveLockHook.store(hook, std::memory_order_release); }
}

class PublicationVisibilityGuard final {
public:
    explicit PublicationVisibilityGuard(
        std::shared_ptr<PublicationVisibilityGate> gate)
        : _gate(std::move(gate)) {
        if (_gate != nullptr) {
            _lock = LockGate(*_gate, false);
        }
    }

    PublicationVisibilityGuard(std::shared_ptr<PublicationVisibilityGate> gate,
        std::try_to_lock_t) : _gate(std::move(gate)) {
        if (_gate != nullptr)
            _lock = LockGate(*_gate, true);
    }

    [[nodiscard]] bool OwnsLock() const noexcept {
        return _gate == nullptr || _lock.owns_lock();
    }

private:
    static std::unique_lock<std::recursive_mutex> LockGate(PublicationVisibilityGate& gate, bool tryOnly) {
        try {
            if (const auto hook = publication_visibility_test::ActiveLockHook.load(std::memory_order_acquire)) hook(&gate, tryOnly);
            if (tryOnly) return std::unique_lock<std::recursive_mutex>(gate.Mutex, std::try_to_lock);
            return std::unique_lock<std::recursive_mutex>(gate.Mutex);
        } catch (const std::system_error&) {
            // Preserve ordinary false try-lock contention; a broken original
            // visibility facility must not become incomplete/failed capture.
            std::fputs("TYE fatal: Host publication visibility synchronization failed.\n", stderr);
            std::abort();
        }
    }
    std::shared_ptr<PublicationVisibilityGate> _gate;
    std::unique_lock<std::recursive_mutex> _lock;
};

}  // namespace tye

#endif  // TYE_CORE_COMMON_PUBLICATION_VISIBILITY_HPP
