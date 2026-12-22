#ifndef TYE_MODULE_SDK_INTERNAL_SYSTEM_HOST_TEST_HOOKS_HPP
#define TYE_MODULE_SDK_INTERNAL_SYSTEM_HOST_TEST_HOOKS_HPP

#include <cstdint>
#include <mutex>
#include <memory>

namespace tye { class ISystemHost; struct HostPlan; }

namespace tye::system_host_test {

// Idle-owner boundary injection only. Never rewind or reopen exhausted slots.
struct Access {
    static std::mutex& StateMutex(const ISystemHost&) noexcept;
    static std::shared_ptr<const HostPlan> Plan(const ISystemHost&);
    static bool SeedSlots(ISystemHost&, std::uint32_t commands, std::uint32_t groups) noexcept;
    static bool SeedNextHostId(std::uint64_t next) noexcept;
    static bool SeedRevisions(ISystemHost&, std::uint64_t revision) noexcept;
};

// Default null, original SDK-image mutex and mode only. Never installed.
using MutexHook = void (*)(const void*, bool tryOnly);
void SetMutexHook(MutexHook hook) noexcept;

enum class CommitPhase : std::uint8_t {
    BeforeLock,
    Validated,
    PreparedParentCaptured,
};

using CommitHook = void (*)(CommitPhase) noexcept;

void SetCommitHook(CommitHook hook) noexcept;

}  // namespace tye::system_host_test

#endif  // TYE_MODULE_SDK_INTERNAL_SYSTEM_HOST_TEST_HOOKS_HPP
