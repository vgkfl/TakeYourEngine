#ifndef TYE_CORE_SCHEDULER_BASE_SCHEDULER_INTEGRATION_HPP
#define TYE_CORE_SCHEDULER_BASE_SCHEDULER_INTEGRATION_HPP

// Internal kernel contract. This header is never installed for modules.

#include <memory>

#include <ModuleSdk/include/Support/tye/common/Result.hpp>

namespace tye {

struct SchedulerTopologyCallbacks final {
    void* Context = nullptr;
    Result<void> (*Prepare)(void*) = nullptr;
    void (*Commit)(void*) noexcept = nullptr;
    void (*Cancel)(void*) noexcept = nullptr;

    [[nodiscard]] bool IsValid() const noexcept {
        return Context != nullptr && Prepare != nullptr && Commit != nullptr &&
               Cancel != nullptr;
    }
};

struct SchedulerEpochBoundaryHandler final {
    void* Context = nullptr;
    void (*BeforeExecutionSwap)(void*) noexcept = nullptr;
    void (*AfterExecutionSwap)(void*) noexcept = nullptr;
    std::shared_ptr<const void> Lifetime;
    // Required decision callback. The legacy Before callback remains a void
    // callback for source compatibility; this callback closes the publication
    // protocol by explicitly approving or rejecting the swap.
    bool (*AllowExecutionSwap)(void*) noexcept = nullptr;

    [[nodiscard]] bool IsValid() const noexcept {
        return Context != nullptr && BeforeExecutionSwap != nullptr &&
               AfterExecutionSwap != nullptr &&
               AllowExecutionSwap != nullptr;
    }
};

}  // namespace tye

#endif  // TYE_CORE_SCHEDULER_BASE_SCHEDULER_INTEGRATION_HPP
