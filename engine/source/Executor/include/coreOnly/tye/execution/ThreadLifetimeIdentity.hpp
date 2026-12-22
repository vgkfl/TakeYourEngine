#ifndef TYE_EXECUTION_THREAD_LIFETIME_IDENTITY_HPP
#define TYE_EXECUTION_THREAD_LIFETIME_IDENTITY_HPP

#include <cstdint>
#include <limits>
#include <mutex>

namespace tye {
// One Host directory owns this authority. Consumers use its original Host
// entrypoints; no per-DSO singleton or caller-supplied identity is accepted.
// The OS TLS value is a numeric token, never an address or a thread ID. It has
// no destructor callback that could outlive the authority's implementation code.
class ThreadLifetimeIdentity final {
public:
    // Internal storage adapter; supplied callbacks/table must outlive authority.
    // Default is the native OS key implementation, not a second token issuer.
    struct Storage {
        bool (*Create)(std::uintptr_t*) noexcept;
        void (*Destroy)(std::uintptr_t) noexcept;
        std::uintptr_t (*Read)(std::uintptr_t) noexcept;
        bool (*Write)(std::uintptr_t, std::uintptr_t) noexcept;
    };
    explicit ThreadLifetimeIdentity(
        std::uintptr_t limit = std::numeric_limits<std::uintptr_t>::max(),
        const Storage* storage = nullptr) noexcept;
    ~ThreadLifetimeIdentity();
    ThreadLifetimeIdentity(const ThreadLifetimeIdentity&) = delete;
    ThreadLifetimeIdentity& operator=(const ThreadLifetimeIdentity&) = delete;
    bool IsValid() const noexcept { return _valid; }
    std::uintptr_t Current() const noexcept;
    // Zero is failure; an issued/burned identity is never reused.
    std::uintptr_t AcquireCurrent() noexcept;
private:
    std::uintptr_t _key = 0;
    std::uintptr_t _next = 1;
    const std::uintptr_t _limit;
    const Storage* _storage;
    bool _valid = false;
    std::mutex _mutex;
};
} // namespace tye
#endif
