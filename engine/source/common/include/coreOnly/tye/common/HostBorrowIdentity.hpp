#ifndef TYE_CORE_HOST_BORROW_IDENTITY_HPP
#define TYE_CORE_HOST_BORROW_IDENTITY_HPP
#include <atomic>
#include <cassert>
#include <cstdint>
#include <common/include/coreOnly/tye/common/CheckedIdentity.hpp>

namespace tye {
// A one-way callback admission gate, shared by all borrowed views of that
// invocation. Closing requests does not release its physical execution roots.
class HostCallbackRequestWindow final {
public:
    HostCallbackRequestWindow() noexcept = default;
    HostCallbackRequestWindow(const HostCallbackRequestWindow&) = delete;
    HostCallbackRequestWindow& operator=(const HostCallbackRequestWindow&) = delete;
    [[nodiscard]] bool IsOpen() const noexcept { return _open; }
    void Close() noexcept { _open = false; }
private:
    bool _open = true;
};

// One Host invocation namespace for native claims, Command/Task and callback
// wrappers. Zero stays exhausted; moving a wrapper never creates authority.
inline std::uint64_t AllocateHostInvocationIdentity() noexcept {
    static std::atomic<std::uint64_t> next{1};
    return TakeIdentity(next);
}

// The current execution frame is shared by every callback-wrapper type.
// A zero-identity frame hides inherited windows while Command/Task code runs;
// wrappers for the same actual callback may share one nonzero identity.
class HostCallbackExecutionScope final {
public:
    explicit HostCallbackExecutionScope(std::uint64_t identity = 0) noexcept
        : _identity(identity), _previous(_active) { _active = this; }
    ~HostCallbackExecutionScope() { Finish(); }
    HostCallbackExecutionScope(const HostCallbackExecutionScope&) = delete;
    HostCallbackExecutionScope& operator=(const HostCallbackExecutionScope&) = delete;
    void Finish() noexcept {
        if (!_open) return;
        assert(_active == this);
        _active = _previous;
        _open = false;
    }
    bool IsCurrent() const noexcept {
        return _open && _identity && _active && _active->_identity == _identity;
    }
    bool IsActualFrame() const noexcept { return _open && _active == this; }
    static std::uint64_t CurrentIdentity() noexcept { return _active ? _active->_identity : 0; }
private:
    const std::uint64_t _identity;
    HostCallbackExecutionScope* _previous;
    bool _open = true;
    static inline thread_local HostCallbackExecutionScope* _active = nullptr;
};

// A borrowed callback window, not a registry or permission ledger. Resolve
// requires both this type's original window and the actual execution frame.
template<class T> class HostCallbackContext final {
public:
    explicit HostCallbackContext(T& owner, std::uint64_t identity) noexcept
        : _execution(identity), _owner(owner), _identity(identity), _previous(_active) { _active = this; }
    ~HostCallbackContext() { _active = _previous; }
    HostCallbackContext(const HostCallbackContext&) = delete;
    HostCallbackContext& operator=(const HostCallbackContext&) = delete;
    void* Context() const noexcept {
        return reinterpret_cast<void*>(static_cast<std::uintptr_t>(_identity));
    }
    static void* Context(const T& owner) noexcept {
        return _active && _active->_execution.IsCurrent() && &_active->_owner == &owner ? _active->Context() : nullptr;
    }
    static T* Resolve(void* opaque) noexcept {
        return opaque && _active && _active->_execution.IsCurrent() && _active->Context() == opaque ? &_active->_owner : nullptr;
    }
private:
    HostCallbackExecutionScope _execution;
    T& _owner;
    std::uint64_t _identity;
    HostCallbackContext* _previous;
    static inline thread_local HostCallbackContext* _active = nullptr;
};

enum class HostBorrowKind : std::uint8_t { Command, Task };
// Internal Host provenance, never module-supplied permission. The execution
// owner verifies current TLS and the admitted subset before constructing it.
struct HostBorrowIdentity final {
    std::uint64_t Invocation = 0, Execution = 0, Plan = 0, Partition = 0, OriginEpoch = 0;
    std::uint64_t CommandHost = 0;
    std::uint32_t CommandSlot = 0, CommandGeneration = 0;
    std::uint32_t OwnerIndex = 0, OwnerGeneration = 0;
    std::uint64_t CodeGeneration = 0;
    std::uint32_t ScopeKind = 0;
    std::uint64_t ScopeIdentity = 0, ScopeGeneration = 0;
    std::uint64_t GroupProvider = 0;
    std::uint32_t GroupIndex = 0, GroupGeneration = 0, TaskIndex = 0, TaskGeneration = 0;
    HostBorrowKind Kind = HostBorrowKind::Command;
    bool IsTask() const noexcept { return Kind == HostBorrowKind::Task; }
    friend bool operator==(const HostBorrowIdentity&, const HostBorrowIdentity&) = default;
};
}
#endif
