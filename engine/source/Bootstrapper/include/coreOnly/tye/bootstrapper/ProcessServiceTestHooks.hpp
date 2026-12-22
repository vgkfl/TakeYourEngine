#ifndef TYE_BOOTSTRAPPER_SERVICE_PROCESS_SERVICE_TEST_HOOKS_HPP
#define TYE_BOOTSTRAPPER_SERVICE_PROCESS_SERVICE_TEST_HOOKS_HPP

// Internal test contract. This header is never installed for modules.

#include <cstddef>
#include <cstdint>

namespace tye::bootstrap { class ProcessService; }

namespace tye::bootstrap::process_service_test {

void SetManagedReapingPaused(bool paused) noexcept;
[[nodiscard]] std::size_t LateReaperPendingCount() noexcept;
[[nodiscard]] std::size_t LateReaperReservedCount() noexcept;
[[nodiscard]] std::size_t LateReaperCapacity() noexcept;
void SetManagedProcessLimit(std::size_t limit) noexcept;
void SetLateReapLimit(std::size_t limit) noexcept;
void FailNextManagedLaunchCommit() noexcept;
void FailNextRestartCommit() noexcept;
// Only seed free, non-exhausted slots; never rewind an issued generation.
[[nodiscard]] bool SeedFreeManagedGeneration(ProcessService&, std::size_t index,
    std::uint32_t generation) noexcept;
[[nodiscard]] bool SeedFreeReapGeneration(std::size_t index,
    std::uint32_t generation) noexcept;

}  // namespace tye::bootstrap::process_service_test

#endif  // TYE_BOOTSTRAPPER_SERVICE_PROCESS_SERVICE_TEST_HOOKS_HPP
