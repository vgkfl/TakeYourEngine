#ifndef TYE_BOOTSTRAPPER_RETAINED_HOST_ROOT_TEST_HOOKS_HPP
#define TYE_BOOTSTRAPPER_RETAINED_HOST_ROOT_TEST_HOOKS_HPP

#include <cstddef>
#include <cstdint>
#include <memory>

namespace tye::bootstrap {

struct RetainedHostRootSnapshot final {
    std::size_t Capacity = 0;
    std::size_t Reserved = 0;
    std::size_t Resident = 0;
    std::size_t Retained = 0;
    std::size_t Reaped = 0;
    std::size_t CodeLifetimesReleased = 0;
    std::size_t CapacityFailures = 0;
    std::size_t WorkerStarts = 0;
    std::size_t WorkerStops = 0;
    std::size_t PumpPasses = 0;
    std::uint64_t PolicyRevision = 0;
    bool WorkerRunning = false;
    bool ProcessStopping = false;
    std::size_t ActiveCallbackWorkers = 0;
    std::size_t QuarantinedCallbackWorkers = 0;
};

[[nodiscard]] RetainedHostRootSnapshot
RetainedHostRootRegistrySnapshotForTesting() noexcept;
void NotifyRetainedHostRootProgressForTesting() noexcept;
using StartMethodCodeLifetimeHook = void (*)(const std::shared_ptr<const void>&) noexcept;
void SetStartMethodCodeLifetimeHookForTesting(StartMethodCodeLifetimeHook hook) noexcept;

}  // namespace tye::bootstrap

#endif  // TYE_BOOTSTRAPPER_RETAINED_HOST_ROOT_TEST_HOOKS_HPP
